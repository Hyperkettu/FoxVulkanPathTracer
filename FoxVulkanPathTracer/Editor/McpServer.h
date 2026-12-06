#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Fox {

	namespace Editor {

		// A Model Context Protocol server (https://modelcontextprotocol.io): lets an AI agent (Claude Code, Claude
		// Desktop, any MCP client) use the editor through tools: the scene, its entities and components, play mode,
		// scripts, cutscenes, files, screenshots and every menu command. Window > AI Agent (MCP) turns it on.
		//
		// Transport: Streamable HTTP on http://127.0.0.1:<port>/mcp (JSON-RPC 2.0; one JSON response per request, no
		// server-sent events). Only this computer can connect; requests from web pages of other origins are refused
		// (an Origin header that is not localhost), and an optional token is required as "Authorization: Bearer ...".
		//
		// The protocol runs on the server's threads. Tools run on the main thread: a call waits in a queue until
		// Pump (every frame) runs it; a tool replies at once or later (after a frame or two, as a screenshot does).
		//
		// No engine types here: arguments, schemas and results are JSON text (McpServer.cpp builds without the
		// precompiled header, to have Winsock to itself).
		class McpServer {
		public:
			// A tool's answer: content is a JSON array of MCP content blocks ({ "type": "text", "text": ... },
			// { "type": "image", "data": base64, "mimeType": "image/png" })
			struct Result {
				std::string content = "[]";
				bool isError = false;

				static Result Text(const std::string& text, bool isError = false);
				static Result Json(const std::string& json);         // Pretty-printed as text
				static Result Error(const std::string& message) { return Text(message, true); }
				static Result Image(const std::string& base64Png, const std::string& caption);
			};
			using Reply = std::function<void(Result)>;

			struct Tool {
				std::string name;
				std::string title;         // For people
				std::string description;   // For the agent: what it does, when to use it
				std::string inputSchema;   // JSON Schema of its arguments (an object)
				bool readOnly = false;     // Changes nothing (an annotation for clients)
				// Runs on the main thread with the arguments (a JSON object as text); calls reply once, now or later
				std::function<void(const std::string& arguments, Reply reply)> run;
			};

			struct Settings {
				bool enabled = false;     // Started with the editor
				int port = 8765;
				bool requireToken = false;
				std::string token;        // Made when first needed
			};

			// What the window shows of the traffic
			struct Activity {
				std::string time;         // hh:mm:ss
				std::string text;         // "tools/call play" ...
				bool isError = false;
			};

			McpServer() = default;
			~McpServer();
			McpServer(const McpServer&) = delete;
			McpServer& operator=(const McpServer&) = delete;

			void SetTools(std::vector<Tool> tools);
			size_t GetToolCount() const;

			// Listens on 127.0.0.1:settings.port. False (and why) if it cannot: the port is taken, ...
			bool Start(const Settings& settings, std::string& error);
			void Stop();
			bool IsRunning() const { return running; }
			int GetPort() const { return port; }
			std::string GetUrl() const;

			// Main thread, every frame: runs the tool calls that came in, and fails the ones waited on too long
			void Pump();

			// Settings/Mcp.json
			static Settings LoadSettings();
			static bool SaveSettings(const Settings& settings, std::string& error);
			static std::string MakeToken();

			// For the window
			std::vector<Activity> GetActivity() const;
			void ClearActivity();
			std::string GetClientName() const;
			uint64_t GetCallCount() const { return calls; }
			bool HasRecentClient(double seconds) const;

		private:
			struct PendingCall {
				std::string tool;
				std::string arguments;
				std::shared_ptr<std::promise<Result>> promise;
				std::chrono::steady_clock::time_point queued;
			};

			void AcceptLoop();
			void ServeConnection(uintptr_t socket);
			// One HTTP request: the status, content type and body of the answer
			void HandleHttp(const std::string& method, const std::string& path, const std::vector<std::pair<std::string, std::string>>& headers,
				const std::string& body, int& status, std::string& contentType, std::string& response, std::vector<std::pair<std::string, std::string>>& extraHeaders);
			// One JSON-RPC message (as text); empty when it was a notification
			std::string HandleMessage(const std::string& message, bool& isNotification);
			Result CallTool(const std::string& name, const std::string& arguments);
			void Log(const std::string& text, bool isError = false);

			mutable std::mutex toolsMutex;
			std::vector<Tool> tools;

			std::mutex queueMutex;
			std::deque<PendingCall> queue;
			// Main thread: calls being run that reply later (failed if the server stops first)
			struct InFlight { std::shared_ptr<std::promise<Result>> promise; std::shared_ptr<bool> replied; };
			std::vector<InFlight> inFlight;

			std::atomic<bool> running{ false };
			std::atomic<bool> stopping{ false };
			uintptr_t listenSocket = ~uintptr_t(0);
			std::thread acceptThread;
			std::mutex connectionsMutex;
			struct Connection { std::thread thread; std::shared_ptr<std::atomic<bool>> done; };
			std::vector<Connection> connections;
			std::vector<uintptr_t> openSockets;

			int port = 0;
			bool requireToken = false;
			std::string token;
			std::string sessionId;

			mutable std::mutex activityMutex;
			std::deque<Activity> activity;
			std::string clientName;
			std::chrono::steady_clock::time_point lastRequest{};
			std::atomic<uint64_t> calls{ 0 };
		};
	}
}
