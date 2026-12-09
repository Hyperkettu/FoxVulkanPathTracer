// The MCP server's transport and protocol (see McpServer.h). Built without the precompiled header: Winsock wants to be
// included before windows.h.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include "FoxVulkanPathTracer/Editor/McpServer.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"
#include "FoxVulkanPathTracer/Core/Version.h"
#include "FoxVulkanPathTracer/Core/Project.h"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Bcrypt.lib")

using json = nlohmann::json;

namespace Fox {

	namespace Editor {

		namespace {
			constexpr const char* SETTINGS_FILE = "Settings/Mcp.json";
			constexpr const char* SERVER_VERSION = FOX_ENGINE_VERSION_STRING; // The engine's
			// Newest first: a client asking for one of these gets it, others get the newest
			const char* const PROTOCOL_VERSIONS[] = { "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05" };
			constexpr size_t MAX_ACTIVITY = 200;
			constexpr size_t MAX_BODY = 64u << 20;      // 64 MiB: a whole script or scene fits
			constexpr int IDLE_SECONDS = 120;            // A kept-alive connection with nothing coming is closed
			constexpr int CALL_TIMEOUT_SECONDS = 180;    // A tool the main thread has not answered by then fails

			const char* const INSTRUCTIONS =
				"You are connected to the Fox engine's editor: a Vulkan path tracer with an entity-component scene, physics, "
				"navigation, skeletal animation, IK, morphs, cutscenes and C# scripting. You can build and test games with it.\n"
				"- Start with get_scene_info and list_entities. Entities are referred to by their id (from list_entities) or by name.\n"
				"- Components are JSON, exactly as the scene file stores them: describe_component shows a component's fields with "
				"their defaults; get_entity shows an entity's; set_component merges the fields given into it.\n"
				"- Scripts are C# classes deriving Fox.Script in Scripts/*.cs: write_script saves and compiles one (and reports "
				"compile errors), list_scripts lists classes and their fields, then attach one with add_script.\n"
				"- play / stop run the game on a copy of the scene: changes made while playing are lost on stop. Save with save_scene.\n"
				"- screenshot shows what the editor's view shows now; get_log shows the engine's and the scripts' output.\n"
				"- Anything else a person can do in the editor is a menu command: list_editor_commands, run_editor_command.";

			std::string Lower(std::string text) {
				std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return text;
			}

			std::string Trim(const std::string& text) {
				const size_t start = text.find_first_not_of(" \t\r\n");
				const size_t end = text.find_last_not_of(" \t\r\n");
				return start == std::string::npos ? std::string() : text.substr(start, end - start + 1);
			}

			std::string Now() {
				const std::time_t now = std::time(nullptr);
				std::tm local{};
				localtime_s(&local, &now);
				char text[16];
				std::strftime(text, sizeof(text), "%H:%M:%S", &local);
				return text;
			}

			const char* StatusText(int status) {
				switch (status) {
				case 200: return "OK";
				case 202: return "Accepted";
				case 204: return "No Content";
				case 400: return "Bad Request";
				case 401: return "Unauthorized";
				case 403: return "Forbidden";
				case 404: return "Not Found";
				case 405: return "Method Not Allowed";
				case 413: return "Payload Too Large";
				default: return "Error";
				}
			}

			bool SendAll(SOCKET socket, const std::string& data) {
				size_t sent = 0;
				while (sent < data.size()) {
					const int n = send(socket, data.data() + sent, static_cast<int>(std::min<size_t>(data.size() - sent, 1 << 20)), 0);
					if (n <= 0) {
						return false;
					}
					sent += static_cast<size_t>(n);
				}
				return true;
			}

			// Requests from a browser carry an Origin: only pages of this computer may talk to the editor
			bool OriginAllowed(const std::string& origin) {
				if (origin.empty() || origin == "null") {
					return true;
				}
				const std::string o = Lower(origin);
				for (const char* host : { "http://localhost", "https://localhost", "http://127.0.0.1", "https://127.0.0.1", "http://[::1]", "https://[::1]" }) {
					const size_t length = std::strlen(host);
					if (o.compare(0, length, host) == 0 && (o.size() == length || o[length] == ':' || o[length] == '/')) {
						return true;
					}
				}
				return false;
			}

			json RpcError(const json& id, int code, const std::string& message) {
				return { { "jsonrpc", "2.0" }, { "id", id }, { "error", { { "code", code }, { "message", message } } } };
			}
		}

		// --- Results ---

		McpServer::Result McpServer::Result::Text(const std::string& text, bool isError) {
			Result result;
			result.content = json::array({ { { "type", "text" }, { "text", text } } }).dump();
			result.isError = isError;
			return result;
		}

		McpServer::Result McpServer::Result::Json(const std::string& text) {
			try {
				return Text(json::parse(text).dump(1, '\t'));
			}
			catch (...) {
				return Text(text);
			}
		}

		McpServer::Result McpServer::Result::Image(const std::string& base64Png, const std::string& caption) {
			Result result;
			json content = json::array();
			content.push_back({ { "type", "image" }, { "data", base64Png }, { "mimeType", "image/png" } });
			if (!caption.empty()) {
				content.push_back({ { "type", "text" }, { "text", caption } });
			}
			result.content = content.dump();
			return result;
		}

		// --- Settings ---

		McpServer::Settings McpServer::LoadSettings() {
			Settings settings;
			try {
				std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(SETTINGS_FILE)));
				if (in) {
					const json j = json::parse(in, nullptr, true, true);
					settings.enabled = j.value("enabled", settings.enabled);
					settings.port = j.value("port", settings.port);
					settings.requireToken = j.value("requireToken", settings.requireToken);
					settings.token = j.value("token", settings.token);
				}
			}
			catch (const std::exception& e) {
				std::cout << "MCP: " << SETTINGS_FILE << ": " << e.what() << "\n";
			}
			settings.port = std::clamp(settings.port, 1, 65535);
			return settings;
		}

		bool McpServer::SaveSettings(const Settings& settings, std::string& error) {
			try {
				std::filesystem::create_directories(std::filesystem::path(SETTINGS_FILE).parent_path());
				std::ofstream out(SETTINGS_FILE);
				if (!out) {
					error = std::string("Cannot write ") + SETTINGS_FILE;
					return false;
				}
				const json j = { { "enabled", settings.enabled }, { "port", settings.port }, { "requireToken", settings.requireToken },
					{ "token", settings.token } };
				out << j.dump(2) << "\n";
				return true;
			}
			catch (const std::exception& e) {
				error = e.what();
				return false;
			}
		}

		std::string McpServer::MakeToken() {
			unsigned char bytes[24] = {};
			BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
			static const char* digits = "0123456789abcdef";
			std::string token;
			for (unsigned char b : bytes) {
				token += digits[b >> 4];
				token += digits[b & 15];
			}
			return token;
		}

		// --- Tools ---

		McpServer::~McpServer() {
			Stop();
		}

		void McpServer::SetTools(std::vector<Tool> newTools) {
			std::lock_guard<std::mutex> lock(toolsMutex);
			tools = std::move(newTools);
		}

		size_t McpServer::GetToolCount() const {
			std::lock_guard<std::mutex> lock(toolsMutex);
			return tools.size();
		}

		// --- Running ---

		bool McpServer::Start(const Settings& settings, std::string& error) {
			Stop();

			WSADATA data;
			if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
				error = "Winsock did not start";
				return false;
			}
			SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (listener == INVALID_SOCKET) {
				error = "No socket: " + std::to_string(WSAGetLastError());
				WSACleanup();
				return false;
			}
			// Only this port of this computer, and nobody else on it while it listens
			BOOL exclusive = TRUE;
			setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
			sockaddr_in address{};
			address.sin_family = AF_INET;
			address.sin_port = htons(static_cast<u_short>(settings.port));
			inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
			if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
				const int code = WSAGetLastError();
				error = code == WSAEADDRINUSE || code == WSAEACCES ? "port " + std::to_string(settings.port) + " is taken by another program"
					: "cannot listen on port " + std::to_string(settings.port) + " (" + std::to_string(code) + ")";
				closesocket(listener);
				WSACleanup();
				return false;
			}
			if (listen(listener, SOMAXCONN) == SOCKET_ERROR) {
				error = "listen failed (" + std::to_string(WSAGetLastError()) + ")";
				closesocket(listener);
				WSACleanup();
				return false;
			}

			listenSocket = static_cast<uintptr_t>(listener);
			port = settings.port;
			requireToken = settings.requireToken && !settings.token.empty();
			token = settings.token;
			sessionId = MakeToken();
			stopping = false;
			running = true;
			acceptThread = std::thread([this] { AcceptLoop(); });
			Log("Listening on " + GetUrl());
			std::cout << "MCP: server listening on " << GetUrl() << "\n";
			return true;
		}

		void McpServer::Stop() {
			if (!running) {
				return;
			}
			stopping = true;
			closesocket(static_cast<SOCKET>(listenSocket));
			listenSocket = ~uintptr_t(0);
			if (acceptThread.joinable()) {
				acceptThread.join();
			}
			std::vector<Connection> finishing;
			{
				std::lock_guard<std::mutex> lock(connectionsMutex);
				for (uintptr_t s : openSockets) {
					shutdown(static_cast<SOCKET>(s), SD_BOTH);
				}
				finishing.swap(connections);
			}
			// Calls still waiting for the main thread fail now, so their connections can finish
			{
				std::lock_guard<std::mutex> lock(queueMutex);
				for (PendingCall& call : queue) {
					call.promise->set_value(Result::Error("The MCP server was stopped in the editor"));
				}
				queue.clear();
			}
			for (InFlight& call : inFlight) {
				if (!*call.replied) {
					*call.replied = true;
					call.promise->set_value(Result::Error("The MCP server was stopped in the editor"));
				}
			}
			inFlight.clear();
			for (Connection& connection : finishing) {
				if (connection.thread.joinable()) {
					connection.thread.join();
				}
			}
			running = false;
			WSACleanup();
			Log("Stopped");
			std::cout << "MCP: server stopped\n";
		}

		std::string McpServer::GetUrl() const {
			return "http://127.0.0.1:" + std::to_string(port) + "/mcp";
		}

		void McpServer::AcceptLoop() {
			const SOCKET listener = static_cast<SOCKET>(listenSocket);
			while (!stopping) {
				SOCKET client = accept(listener, nullptr, nullptr);
				if (client == INVALID_SOCKET) {
					if (stopping) {
						break;
					}
					continue;
				}
				DWORD timeout = IDLE_SECONDS * 1000;
				setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
				BOOL noDelay = TRUE;
				setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

				std::lock_guard<std::mutex> lock(connectionsMutex);
				// Connections that ended give back their threads
				for (auto it = connections.begin(); it != connections.end();) {
					if (*it->done) {
						it->thread.join();
						it = connections.erase(it);
					}
					else {
						++it;
					}
				}
				auto done = std::make_shared<std::atomic<bool>>(false);
				openSockets.push_back(static_cast<uintptr_t>(client));
				connections.push_back({ std::thread([this, client, done] {
					ServeConnection(static_cast<uintptr_t>(client));
					*done = true;
				}), done });
			}
		}

		void McpServer::ServeConnection(uintptr_t handle) {
			const SOCKET socket = static_cast<SOCKET>(handle);
			std::string buffer;
			char chunk[16384];
			bool keepAlive = true;

			while (keepAlive && !stopping) {
				// The head
				size_t headEnd;
				while ((headEnd = buffer.find("\r\n\r\n")) == std::string::npos) {
					const int n = recv(socket, chunk, sizeof(chunk), 0);
					if (n <= 0 || buffer.size() > (1 << 20)) {
						keepAlive = false;
						break;
					}
					buffer.append(chunk, n);
				}
				if (!keepAlive) {
					break;
				}
				std::istringstream head(buffer.substr(0, headEnd));
				buffer.erase(0, headEnd + 4);

				std::string requestLine;
				std::getline(head, requestLine);
				std::istringstream request(Trim(requestLine));
				std::string method, target, version;
				request >> method >> target >> version;

				std::vector<std::pair<std::string, std::string>> headers;
				size_t contentLength = 0;
				std::string line;
				while (std::getline(head, line)) {
					const size_t colon = line.find(':');
					if (colon == std::string::npos) {
						continue;
					}
					const std::string name = Lower(Trim(line.substr(0, colon)));
					const std::string value = Trim(line.substr(colon + 1));
					headers.emplace_back(name, value);
					if (name == "content-length") {
						contentLength = static_cast<size_t>(std::strtoull(value.c_str(), nullptr, 10));
					}
					if (name == "connection" && Lower(value) == "close") {
						keepAlive = false;
					}
				}
				if (version == "HTTP/1.0") {
					keepAlive = false;
				}

				int status = 200;
				std::string contentType = "application/json";
				std::string response;
				std::vector<std::pair<std::string, std::string>> extra;
				if (contentLength > MAX_BODY) {
					status = 413;
					response = RpcError(nullptr, -32600, "Request too large").dump();
					keepAlive = false;
				}
				else {
					// The body
					while (buffer.size() < contentLength) {
						const int n = recv(socket, chunk, sizeof(chunk), 0);
						if (n <= 0) {
							keepAlive = false;
							break;
						}
						buffer.append(chunk, n);
					}
					if (buffer.size() < contentLength) {
						break;
					}
					const std::string body = buffer.substr(0, contentLength);
					buffer.erase(0, contentLength);
					const size_t query = target.find('?');
					HandleHttp(method, query == std::string::npos ? target : target.substr(0, query), headers, body, status, contentType, response, extra);
				}

				std::string out = "HTTP/1.1 " + std::to_string(status) + " " + StatusText(status) + "\r\n";
				if (!response.empty()) {
					out += "Content-Type: " + contentType + "\r\n";
				}
				out += "Content-Length: " + std::to_string(response.size()) + "\r\n";
				out += keepAlive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
				for (const auto& [name, value] : extra) {
					out += name + ": " + value + "\r\n";
				}
				out += "\r\n";
				out += response;
				if (!SendAll(socket, out)) {
					break;
				}
			}

			shutdown(socket, SD_BOTH);
			closesocket(socket);
			std::lock_guard<std::mutex> lock(connectionsMutex);
			openSockets.erase(std::remove(openSockets.begin(), openSockets.end(), handle), openSockets.end());
		}

		void McpServer::HandleHttp(const std::string& method, const std::string& path, const std::vector<std::pair<std::string, std::string>>& headers,
			const std::string& body, int& status, std::string& contentType, std::string& response, std::vector<std::pair<std::string, std::string>>& extra) {
			auto header = [&](const char* name) {
				for (const auto& [key, value] : headers) {
					if (key == name) return value;
				}
				return std::string();
			};

			if (!OriginAllowed(header("origin"))) {
				status = 403;
				response = RpcError(nullptr, -32600, "Origin not allowed").dump();
				Log("Refused a request from " + header("origin"), true);
				return;
			}
			if (requireToken && header("authorization") != "Bearer " + token) {
				status = 401;
				extra.emplace_back("WWW-Authenticate", "Bearer");
				response = RpcError(nullptr, -32600, "A token is required: Authorization: Bearer <the token in Window > AI Agent (MCP)>").dump();
				Log("Refused a request without the token", true);
				return;
			}

			if (path != "/mcp" && path != "/mcp/" && path != "/") {
				status = 404;
				contentType = "text/plain";
				response = "Not found: the MCP endpoint is /mcp";
				return;
			}
			if (method == "GET") {
				if (path == "/") {
					contentType = "text/plain";
					response = "Fox engine editor: MCP server at " + GetUrl();
					return;
				}
				// No server-sent event stream
				status = 405;
				extra.emplace_back("Allow", "POST, DELETE");
				return;
			}
			if (method == "DELETE") {
				Log("Session ended by " + GetClientName());
				status = 200;
				return;
			}
			if (method == "OPTIONS") {
				status = 204;
				return;
			}
			if (method != "POST") {
				status = 405;
				extra.emplace_back("Allow", "POST, DELETE");
				return;
			}

			{
				std::lock_guard<std::mutex> lock(activityMutex);
				lastRequest = std::chrono::steady_clock::now();
			}

			json message;
			try {
				message = json::parse(body);
			}
			catch (const std::exception& e) {
				status = 400;
				response = RpcError(nullptr, -32700, std::string("Parse error: ") + e.what()).dump();
				return;
			}

			bool anyResponse = false;
			if (message.is_array()) {
				json answers = json::array();
				for (const json& item : message) {
					bool notification = false;
					const std::string answer = HandleMessage(item.dump(), notification);
					if (!notification && !answer.empty()) {
						answers.push_back(json::parse(answer));
					}
				}
				anyResponse = !answers.empty();
				if (anyResponse) {
					response = answers.dump();
				}
			}
			else {
				bool notification = false;
				response = HandleMessage(body, notification);
				anyResponse = !notification && !response.empty();
				if (message.is_object() && message.value("method", "") == "initialize") {
					extra.emplace_back("Mcp-Session-Id", sessionId);
				}
			}
			if (!anyResponse) {
				status = 202;
				response.clear();
			}
		}

		std::string McpServer::HandleMessage(const std::string& text, bool& isNotification) {
			json message;
			try {
				message = json::parse(text);
			}
			catch (...) {
				return RpcError(nullptr, -32700, "Parse error").dump();
			}
			if (!message.is_object()) {
				return RpcError(nullptr, -32600, "Invalid request").dump();
			}
			isNotification = !message.contains("id");
			const json id = message.value("id", json());
			const std::string method = message.value("method", "");
			const json params = message.contains("params") && message["params"].is_object() ? message["params"] : json::object();

			if (method.empty()) {
				// A response to something we never asked: nothing to answer
				isNotification = true;
				return {};
			}
			if (isNotification) {
				if (method == "notifications/initialized") {
					Log("Client ready: " + GetClientName());
				}
				return {};
			}

			auto ok = [&](json result) {
				return json{ { "jsonrpc", "2.0" }, { "id", id }, { "result", std::move(result) } }.dump();
			};

			try {
				if (method == "initialize") {
					const std::string asked = params.value("protocolVersion", "");
					std::string version = PROTOCOL_VERSIONS[0];
					for (const char* known : PROTOCOL_VERSIONS) {
						if (asked == known) version = known;
					}
					std::string name = "client";
					if (params.contains("clientInfo") && params["clientInfo"].is_object()) {
						name = params["clientInfo"].value("name", name);
						const std::string clientVersion = params["clientInfo"].value("version", "");
						if (!clientVersion.empty()) name += " " + clientVersion;
					}
					{
						std::lock_guard<std::mutex> lock(activityMutex);
						clientName = name;
					}
					Log("Connected: " + name + " (protocol " + version + ")");
					std::cout << "MCP: " << name << " connected\n";
					return ok({
						{ "protocolVersion", version },
						{ "capabilities", { { "tools", { { "listChanged", false } } } } },
						{ "serverInfo", { { "name", "fox-engine" }, { "title", "Fox engine editor" }, { "version", SERVER_VERSION } } },
						{ "instructions", INSTRUCTIONS },
					});
				}
				if (method == "ping") {
					return ok(json::object());
				}
				if (method == "tools/list") {
					json list = json::array();
					std::lock_guard<std::mutex> lock(toolsMutex);
					for (const Tool& tool : tools) {
						json schema;
						try {
							schema = json::parse(tool.inputSchema.empty() ? "{}" : tool.inputSchema);
						}
						catch (...) {
							schema = json::object();
						}
						if (!schema.contains("type")) schema["type"] = "object";
						json entry = { { "name", tool.name }, { "description", tool.description }, { "inputSchema", schema } };
						if (!tool.title.empty()) entry["title"] = tool.title;
						entry["annotations"] = { { "readOnlyHint", tool.readOnly }, { "openWorldHint", false } };
						list.push_back(std::move(entry));
					}
					return ok({ { "tools", list } });
				}
				if (method == "tools/call") {
					const std::string name = params.value("name", "");
					const json arguments = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
					{
						std::lock_guard<std::mutex> lock(toolsMutex);
						if (std::none_of(tools.begin(), tools.end(), [&](const Tool& t) { return t.name == name; })) {
							Log("Unknown tool " + name, true);
							return RpcError(id, -32602, "Unknown tool: " + name).dump();
						}
					}
					calls++;
					const Result result = CallTool(name, arguments.dump());
					std::string summary = arguments.dump();
					if (summary.size() > 90) summary = summary.substr(0, 87) + "...";
					Log(name + " " + summary + (result.isError ? "  -> error" : ""), result.isError);
					json content;
					try {
						content = json::parse(result.content);
					}
					catch (...) {
						content = json::array({ { { "type", "text" }, { "text", result.content } } });
					}
					return ok({ { "content", content }, { "isError", result.isError } });
				}
				// Not offered, but harmless to answer
				if (method == "resources/list") return ok({ { "resources", json::array() } });
				if (method == "resources/templates/list") return ok({ { "resourceTemplates", json::array() } });
				if (method == "prompts/list") return ok({ { "prompts", json::array() } });
				if (method == "logging/setLevel") return ok(json::object());
				return RpcError(id, -32601, "Method not found: " + method).dump();
			}
			catch (const std::exception& e) {
				return RpcError(id, -32603, std::string("Internal error: ") + e.what()).dump();
			}
		}

		McpServer::Result McpServer::CallTool(const std::string& name, const std::string& arguments) {
			PendingCall call;
			call.tool = name;
			call.arguments = arguments;
			call.promise = std::make_shared<std::promise<Result>>();
			call.queued = std::chrono::steady_clock::now();
			std::future<Result> future = call.promise->get_future();
			{
				std::lock_guard<std::mutex> lock(queueMutex);
				if (stopping) {
					return Result::Error("The MCP server is stopping");
				}
				queue.push_back(std::move(call));
			}
			if (future.wait_for(std::chrono::seconds(CALL_TIMEOUT_SECONDS)) != std::future_status::ready) {
				return Result::Error("The editor did not finish " + name + " in " + std::to_string(CALL_TIMEOUT_SECONDS)
					+ " s (is its window minimized? A minimized editor draws no frames)");
			}
			return future.get();
		}

		void McpServer::Pump() {
			std::deque<PendingCall> now;
			{
				std::lock_guard<std::mutex> lock(queueMutex);
				now.swap(queue);
			}
			for (PendingCall& call : now) {
				std::function<void(const std::string&, Reply)> run;
				{
					std::lock_guard<std::mutex> lock(toolsMutex);
					for (const Tool& tool : tools) {
						if (tool.name == call.tool) run = tool.run;
					}
				}
				auto promise = call.promise;
				auto replied = std::make_shared<bool>(false);
				Reply reply = [promise, replied](Result result) {
					if (*replied) return;
					*replied = true;
					promise->set_value(std::move(result));
				};
				if (!run) {
					reply(Result::Error("Unknown tool: " + call.tool));
					continue;
				}
				try {
					run(call.arguments, reply);
				}
				catch (const std::exception& e) {
					reply(Result::Error(call.tool + " failed: " + e.what()));
				}
				catch (...) {
					reply(Result::Error(call.tool + " failed"));
				}
				if (!*replied) {
					inFlight.push_back({ promise, replied });
				}
			}
			inFlight.erase(std::remove_if(inFlight.begin(), inFlight.end(), [](const InFlight& call) { return *call.replied; }), inFlight.end());
		}

		// --- Activity ---

		void McpServer::Log(const std::string& text, bool isError) {
			std::lock_guard<std::mutex> lock(activityMutex);
			activity.push_back({ Now(), text, isError });
			while (activity.size() > MAX_ACTIVITY) {
				activity.pop_front();
			}
		}

		std::vector<McpServer::Activity> McpServer::GetActivity() const {
			std::lock_guard<std::mutex> lock(activityMutex);
			return std::vector<Activity>(activity.begin(), activity.end());
		}

		void McpServer::ClearActivity() {
			std::lock_guard<std::mutex> lock(activityMutex);
			activity.clear();
		}

		std::string McpServer::GetClientName() const {
			std::lock_guard<std::mutex> lock(activityMutex);
			return clientName;
		}

		bool McpServer::HasRecentClient(double seconds) const {
			std::lock_guard<std::mutex> lock(activityMutex);
			return lastRequest.time_since_epoch().count() != 0
				&& std::chrono::duration<double>(std::chrono::steady_clock::now() - lastRequest).count() < seconds;
		}
	}
}
