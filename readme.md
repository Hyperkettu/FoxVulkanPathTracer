# 🦊 Fox Vulkan Path Tracing Renderer

A low-level forward path tracing renderer built from scratch using the **Vulkan API** and **C++**

![Fox Vulkan Path Tracing Renderer Screenshot](FoxVulkanPathTracer/Textures/box.png)

## 📌 Overview

The **Fox Vulkan Path Tracing Renderer** leverages modern GPU hardware to produce photorealistic imagery. It features robust support for the glTF 2.0 standard and utilizes a physically based rendering (PBR) pipeline to accurately simulate light interaction.

* **API:** Vulkan (Modern C++ binding)
* **Shading Model:**  Physically Based Rendering (PBR) using the Cook-Torrance microfacet BRDF.
* **Format:** Industry-standard glTF 2.0 (both `.gltf` and `.glb` files).

---

## 🚀 Key Features

* **Pipeline:** Engineered from the ground up to utilize hardware-accelerated ray tracing and modern memory management.
* **glTF 2.0 Asset Loading:** Built-in parser supporting both binary (`.glb`) and text-based (`.gltf`) scenes.
* **Parallel loading:** Most of a scene's load time is decoding images. Before a scene is built, the model files it
  needs and the image files of its terrain and trees are read and decoded on all cores at once (`Core/Parallel.h`);
  the build then only uploads them to the GPU.
* **Path Tracing** Iterative, unbiased path tracer with multiple importance sampling, Russian roulette and soft shadows.
  What the camera sees sends its shadow ray to one of five candidates (the sky and four lights), picked by what they would
  bring: with one picked blindly most pixels were black in any one frame, and DLSS, given so little, left a dark trail
  behind whatever moved and smeared the shadows. In Hyperfox at Laptop 30 fps: 20 -> 23 ms of GPU time a frame.
  With a single bounce (Laptop 25 fps, or lighter when hot) the light falling on what the bounce hits still counts.
* **Physically Based Shading** Layered glTF metallic-roughness BSDF: GGX microfacet specular (visible-normal importance sampling,
  height-correlated Smith, multiple-scattering energy compensation) over an energy-conserving diffuse layer, plus thin glass.
  Supports base colour, metallic-roughness, normal, occlusion (also packed with metallic-roughness as one ORM image) and emissive textures and `KHR_texture_transform`, scrolling
  textures (a material's `"uvScroll": [u, v]` extra, UV per second: flowing water, lava; with `"uvFlow": seconds` as well
  they stream without ever jumping: two copies of the colour and emission, half that apart, each slides for that long and
  crossfades with the other, and is exactly in place in the middle of its slide), `KHR_materials_transmission`, `KHR_materials_specular`, `KHR_materials_emissive_strength`, `KHR_materials_ior`,
  `KHR_materials_volume`, and `alphaMode`: `MASK` cuts holes where the base colour's alpha is under `alphaCutoff` (leaves, cut-out wisps), and `BLEND`
  is soft (each point is there with the probability of its alpha, so layers blend in any order). Masked and scrolling together they make animated
  effects in a model itself. Hyperfox's portal door has a vortex (built by its `Tools/make_portal_door_vortex.py`): its
  painting mapped by angle and log radius, so flowing streams it spiralling into the depth, with sparkles and a still rim.
* **Texture filtering** Textures load with full mip chains (made on the GPU) and are filtered anisotropically. Each ray
  carries a ray cone: a camera ray widens by a pixel's angle, rough bounces widen it further, and where it hits, its
  footprint on the surface becomes the UV gradients of the texture samples (triplanar terrain layers included). Distant
  and slanted ground is filtered instead of breaking into grain and shimmer, and reflections and bounce light read
  coarser levels. The level is one finer than the footprint, since DLSS gathers several jittered samples into a
  pixel. Cut-out textures (leaves) get the average visible colour under their clear texels, so their smaller levels
  keep the leaf colour. Alpha tests still read the full-size level, so the cut-outs match the opacity micromaps.
* **Specular anti-aliasing** The same footprint filters reflections: where a surface bends more within one pixel than
  its roughness spreads light (a finely detailed or displaced mirror seen from afar), the bend is added to its roughness
  (`Shaders/surface.slang`). The pixel shows its facets' average instead of single white dots (sky glints at grazing
  angles), and up close the surface is a sharp mirror again. Flat and smoothly curved surfaces are unaffected.
* **Refraction** Solid glass bends light where it enters and leaves, with exact dielectric Fresnel reflection, total
  internal reflection, rough (frosted) glass through GGX microfacets and coloured absorption inside (Beer–Lambert).
  The default scene (`Scenes/default.json`) has a glass ball in the foreground.
* **Lighting** Importance-sampled HDR environment map (each scene picks its own), emissive quads as area lights, and light components: a sun with soft shadows, point, spot and area lights.
* **Shapes** Besides spheres, **cubes and cuboids**, **planes**, **cylinders** and **cones**: Create > Cube / Plane / Cylinder / Cone
  (on the ground at the view's centre), Add Component > Mesh, or the Inspector's **Mesh** type (switching between shapes keeps the
  material).
  * **Size:** a cube's width, height and depth (a cuboid when they differ), a plane's width and depth (it faces up), a cylinder's
    or cone's radius and height. The entity's scale applies on top.
  * **Tiled textures:** off, a texture (from a **Material** component or the emissive map) stretches once over each face, round
    a cylinder or cone and over its caps. On, it repeats every **Tile size** metres, so a bigger wall or floor gets more tiles
    instead of bigger ones.
  * The same colour, roughness, metal, glass and emission settings as a sphere; a glowing shape lights its surroundings.
  * **Physics (Auto):** a box for a cube, a thin box under a plane, the convex hull for a cylinder or cone. Shapes also block
    navigation, foliage and cloth.
  * Saved with the scene (`"type": "cube"`, `"size"`, `"radius"`, `"height"`, `"tiled"`, `"tileSize"`). Scripts:
    `Scene.Spawn("cube" / "plane" / "cylinder" / "cone", position)` and `Entity.Mesh.ShapeSize`.
* **Emissive surfaces** Every surface that glows lights its surroundings:
  * glTF models: `emissiveFactor` × `KHR_materials_emissive_strength` × the emissive map;
  * spheres and the other shapes: Inspector > **Emission**, **Emission strength** and **Emissive map**, or the **Lamp (glowing)** preset (spheres); saved with the scene.
  * Every glowing triangle is a light. A glowing sphere under 1 m gets 32 segments (about 2000 lights) and small spheres fewer segments. A script that only makes a glow brighter or dimmer (`Material.SetScalar`) updates the lights in place, with no rebuild. Starting or stopping a glow rebuilds the scene.

  Each emissive triangle is also a light (at most 65536 per mesh). Light sampling picks one with a chance in proportion to the power it gives off, and the light at the sampled point is read from the emissive map. Hits on glowing surfaces are weighed against light sampling (multiple importance sampling), so small, bright emitters come out clean rather than as fireflies. When there are both, half of the light samples go to the sun and lamps, half to emissive surfaces.
* **Displacement Mapping** Surfaces are tessellated and displaced when a model loads, so the relief is real geometry
  (silhouettes, shadows, reflections). Height maps can be assigned per material; models without them (glTF has no slot
  for displacement) get heights reconstructed from their normal maps.
* **Surface detail** Any model or shape can be made more detailed in the Inspector (Mesh > **Surface detail**): its triangles
  subdivided, rounded and displaced, then baked into a model file of its own (see *Surface detail* below).
* **Denoising** Pluggable denoisers, switchable at runtime:
  * **DLSS Ray Reconstruction** (NVIDIA, optional): neural denoising + anti-aliasing with the newest transformer model.
  * **SVGF** (Spatiotemporal Variance-Guided Filtering): temporal reprojection + variance-guided a-trous wavelet filter, in compute shaders.
  * **Accumulation**: plain averaging while the camera is still, as the ground-truth reference.
* **HDR Pipeline** Floating point rendering and a tone mapping pass with exposure control.
* **Tone mapping** Six curves from the scene's light to the screen's, chosen in the Environment window's **Image** section
  (**Tone mapping**) and saved with the scene (`"image": { "toneMapper": "aces" }`):
  * **AgX** (`agx`, the default): Troy Sobotka's AgX with a punchier look. Hues stay steady and bright colours roll off to
    white, which suits path traced skies and lights.
  * **ACES filmic** (`aces`): Stephen Hill's fit of the ACES transforms. Contrasty and saturated, film-like.
  * **Uncharted 2 (Hable)** (`hable`): John Hable's filmic curve. A soft shoulder, gentle on highlights.
  * **Reinhard** (`reinhard`): extended Reinhard on luminance, white at 6. Simple, keeps hues, flatter.
  * **Khronos PBR Neutral** (`pbr_neutral`): base colours show as authored up to bright light. For product shots.
  * **Gran Turismo (Uchimura)** (`gran_turismo`): a toe, a long linear middle and a smooth shoulder.

  Scripts can change it while the game runs, for example as a game setting: `Screen.ToneMapper = ToneMapper.Aces;`,
  and `Screen.ResetToneMapper()` for the scene's again. Like the other `Screen` effects, it is undone when play stops.
* **Image grade** The Environment window's **Image** section sets exposure (stops, before the tone curve), then brightness,
  contrast (about mid grey; above 1 it eases into black and white, so dark shadows keep their detail) and saturation (against the luma) on the tone mapped image (`Shaders/tonemapping_frag.slang`).
  All four are saved with the scene (`"environment": { "image": { ... } }`), and **Reset image** brings back the neutral grade.
* **Bloom** Bright light glows into its surroundings: lamps, crystals, the portal, sunlight on water. The image is halved
  seven times and blurred back up (`Shaders/bloom.slang`, the filters of Call of Duty: Advanced Warfare), a lone bright
  pixel of path tracing noise averaged away first so it cannot make a blotch. The **Bloom** slider in the Image section
  says how much of the light is spread (0: off and free; 0.03 subtle, 0.2 dreamy); saved with the scene (`image.bloom`).
* **Zoom blur** The image smears towards a centre, more the further a pixel is from it, so the centre stays sharp. Use it for a dash, a warp
  or a hit. In the Image section, **Zoom blur** sets how far towards the centre the smear reaches (0: off; 0.05 a hint, 0.1 a dash, 0.3 a
  warp). **Zoom blur centre** sets where it stays sharp, in 0..1 of the screen from the top left. Both are saved with the scene
  (`image.zoomBlur`, `zoomBlurCenterX/Y`). The tone mapping pass averages 24 samples of linear light along the line to the centre,
  bloom included, so bright lamps streak. Per-pixel jittered steps turn banding into fine grain, and the game UI stays sharp.
  * **Scripts:** `Screen.ZoomBlur = 0.15f` and `Screen.ZoomBlurCenter = new Vector2(0.25f, 0.3f)` take over from the scene's
    values while the game plays, edit mode included. `Screen.ResetZoomBlur()` goes back to the scene's, and play stopping undoes them. To centre it
    on a point of the world, use `Screen.FromWorld(point, out var p, out _)` and then `p / Screen.Size`.
* **Normal view** Shows the normal of the surface seen at each pixel as a colour (n × 0.5 + 0.5), for checking normal maps,
  meshes and decals. **Render > View** switches between **Image**, **World Normals** and **View Normals**. In world normals, +x is red,
  +y (up) green and +z blue, so flat ground is green. In view normals, right is red, up green and towards the camera blue, so a
  surface facing the camera is blue-violet. The sky is black. These are the path tracer's shading normals from its G-buffer, with
  normal maps and decals applied. They are turned to face the viewer because every surface is double sided, and where a mirror or
  glass is in the way they belong to what it shows. The final pass reads them directly, with no denoising, tone mapping or bloom.
* **Outline** Draws a glowing border around an object, for example to show that the player can use it: a crisp line along its
  silhouette and a soft glow around it. On a mesh, **Outline** sets how strong it is (0: none), with **Outline colour** and
  **Outline width** (how far the glow reaches, in pixels on a 1080 pixels high display, so it looks the same at any distance).
  Models (animated ones too), shapes and trees can have one; no rebuild is needed. Saved as `"outline"` on the mesh.
  * **Scripts:** `Entity.SetOutline(color, strength, width)` outlines the entity and everything under it, and `ClearOutline()`
    takes it away. Call it each frame to fade or pulse it. Stopping play goes back to the scene's.
  * **How it is drawn:** the objects' triangles are rasterized into a mask at the display's resolution, and the border is drawn
    around it over the finished image (`OutlineRenderer`). It is hidden where something is in front of the object, and isn't
    seen in mirrors or through glass. Leaves count as whole cards. It costs nothing while no object has one, and about
    0.1 ms for an item on the ground.
* **Wireframe** Draws a mesh's or the terrain's triangle edges over the rendered image: the **Wireframe** checkbox next to
  **Rendered** on a mesh (models, shapes and trees), or at the top of the Terrain window (detail patches included). Toggling
  needs no rebuild. The lines are about a pixel wide at any distance, in **Wireframe colour** (Environment > Image, orange
  by default). They are drawn after denoising and tone mapping, so they stay crisp and unlit. Each hit reports its distance to
  the triangle's nearest edge (`HitPayload.edgeDistance`). raygen turns it into line coverage for objects flagged
  wireframe (a per-instance bit) and keeps that in the G-buffer albedo's alpha, which the tone mapping pass blends over the
  image. Only what the camera sees directly gets lines: not reflections, or what is seen through glass. Dense meshes and
  far terrain fill in solid. Saved as `"wireframe": true` on the mesh or the terrain. The MCP tool `terrain` takes `wireframe`,
  and `set_component` sets it on a mesh.
  The setting isn't saved.
  * **Scripts:** `Screen.View = ScreenView.WorldNormals` (or `ViewNormals`, `Image`) takes over from the menu while the game plays,
    edit mode included. `Screen.ResetView()` goes back to the menu's view, and play stopping undoes it.
* **GPU Profiler** Window > **GPU Profiler** (or F1 "gpu profiler") shows:
  * the GPU's busy time and the CPU frame time as graphs of the last 240 frames;
  * each pass's averaged GPU time from timestamp queries (skin, LOD select, clusters, instances, TLAS, trace, denoise, tonemap);
  * what the acceleration structures hold:
    * **Triangles traced**: the triangles in the visible TLAS instances, counting each instance, plus the tree clusters selected this frame (estimated);
    * **Triangles stored**: each BLAS once;
    * the BLAS count and memory, TLAS instances, cluster memory, vertices, materials and lights;
  * paths per second;
  * this process's video memory use against the driver's budget (`VK_EXT_memory_budget`, when the driver has it).
* **Skinning & Wind** Skinned meshes are deformed on the GPU every frame (linear blend skinning in a compute shader,
  acceleration structures refitted). A procedural tree is built out of cylinders with a bone per cylinder, and every
  joint is an angular spring pushed by gusty wind. One wind direction for the whole scene: every tree sways the same way.
* **Game UI and text** Vector text in any TrueType / OpenType font from `Fonts/`. The Content Browser lists that folder, and double-clicking a font adds a UI text in it.
  * **How text is drawn:** glyph outlines (their quadratic and cubic curves) are flattened as finely as the size needs, laid out with the font's advances and kerning, and filled by triangulating them, holes and all. Nothing is a bitmap, so edges stay sharp at any size. A missing character leaves a space-wide gap. Code: `Text/VectorText`, triangulation after mapbox/earcut.
  * **Adding fonts:** put `.ttf` or `.otf` files in `Fonts/` (subfolders too). There is no list to edit: the Inspector's **Font** list reads the folder every few seconds, and **Folder** next to it opens it. Or drop font files onto the editor window: each is checked, copied to `Fonts/` and listed at once, and the selected text takes it. A copy of a font already there is not made again; a different file with the same name is saved as `Name (2).ttf`. A text set to **Default** uses the first font in `Fonts/`, and keeps it while that file is there. A text whose file was taken away shows **(missing)** in red.
  * **Fonts from scripts:** `UI.SetFont(entity, "Fonts/Name.ttf")` (a bare `"Name.ttf"` is looked for in `Fonts/`, `""` is the default), `UI.GetFont(entity)` and `UI.Fonts()`. Write the full path so that a published game takes the font along.
  * **Text component** (**Create > UI** or **Create > Text**, or added in the Inspector), by where it is and its style:
    * **Screen, flat:** the game's UI, drawn over the image and under the editor. It sits at a screen position with a pivot and a layer, at a size in pixels at 1080 lines, so it scales with the window. Edges get a one-pixel anti-aliased fringe.
    * **World, flat:** a sign of real geometry, lit, shadowed and reflected like everything else. **Billboard** turns it to face the camera every frame.
    * **World, 3D:** extruded letters (Depth). **Subdivisions** split every triangle in four, up to 5 times. A **Displacement** height map over the text's bounds then moves the surface along its smoothed normals. Positions are welded, so no cracks open between faces and walls.
    * **Screen, 3D:** extruded letters held 25 cm in front of the camera, placed and sized like UI text and lit by the world around the camera. Only camera rays see them (instance mask `INSTANCE_MASK_UI`), so they cast no shadows and show in no reflections.
  * **Decorated text:** a **Fill image** textures the text over its bounds, and a **Mask** cuts it out where the mask is transparent, or dark if it has no alpha. Both work in the UI and in the world, where they combine into one texture with the alpha tested. In the world, text can also have roughness, metallic and **Glow** (emission, so neon signs light their surroundings).
  * **Sprite component** (Create > UI > Sprite, or **Panel**: a dark see-through box to hold others): an image on the screen, with a mask, a colour, and its image's proportions kept if wanted.
  * **UI layout:** every UI element (sprite or screen text) has a layout in its parent's rectangle. The parent is the screen, or the nearest UI element above it in the Hierarchy.
    * **Anchors:** a point (a corner, an edge, the middle), or two points apart on an axis so that it stretches across its parent. The Inspector has presets.
    * **Offset and size:** in pixels from the anchor; when stretched, the size is added to the stretch.
    * **Pivot, rotation, scale and layer:** the layer orders siblings. Parents are drawn first, and children follow their transform, alpha and tint.
    * **Scaling:** pixels are of a reference resolution, 1920 × 1080 by default (Environment > UI canvas). The whole UI scales with the window by its width, its height, or between the two (**Match**). Anchored elements keep their corners, and stretched ones keep spanning the screen.
    * **Create:** Create > UI puts a new element under the selected one when that is a UI element.
    * **Moving with the mouse:** in edit mode, click a sprite or screen text in the view to select it and drag it to move it, in whole pixels. **Ctrl** moves in steps of ten pixels, **Shift** along one axis, and **Ctrl+Z** / **Ctrl+Y** undo and redo these moves.
      * Children move with their parent: a selected element is also dragged by what is on it. A click on a button's label selects the button, and another click the label.
      * An element that fills the screen is passed through; select it in the Hierarchy. Elements a UI state machine lays out, and those on world canvases, aren't dragged. **Edit > Move UI with Mouse** turns it off.
  * **UI animation component:** steps played in sequence, each starting after the one before or **with the previous** one.
    * **Properties:** position (an offset in pixels), scale, rotation, alpha and tint, each step taking one property from where the steps before left it (or from its own **From**) to a value.
    * **Timing:** each step has a duration, a delay and an easing. There are 22 easings: linear, and in, out and in-out versions of sine, quad, cubic, expo, back, elastic and bounce.
    * **Playback:** Once, Loop or Ping-pong, at a speed. Animations play when the game starts and preview in edit mode. Scripts call `UI.Play(entity)` and `UI.Stop(entity)`.
    * **Examples:** pop in, slide in, bounce down, pulse, spin and wobble, in the Inspector's example list.
  * **UI button component:** makes a sprite or screen text clickable, in play mode and in edit mode.
    * **Feedback:** a hover tint and scale, and a pressed scale.
    * **Action:** a click plays the UI animations of the entities named in **Play on click** from the start, with their children's if wanted. In the editor a click also selects the button, but not what is behind it; dragging it is not a click.
    * **Switch on click:** a click also makes the entities named in **Switch on click** active, for **For (s)** seconds, and then inactive again; a click meanwhile starts the time over, and 0 seconds leaves them on. This works in edit mode and play mode alike, without a script.
    * **Pointer:** outside edit mode the mouse normally looks around. While any UI button is on the screen the pointer is freed to click, and the right mouse button looks around. When the buttons are gone, the mouse looks around again.
    * **Scripts:** `UI.Clicked(entity)` tells whether the button was clicked this frame.
    * **Go to state on click:** a UI layout state to go to (below): `Options`, or `Machine: Options` for the machine on the entity of that name.
  * **UI draggable component:** the player can drag the sprite or screen text with the mouse while the game plays (inventory items, sliders, windows). The pointer is freed for it as for buttons.
    * **Limits:** an **Axis** (both, horizontal, vertical), **Stay inside** its parent's rectangle, and a **Snap** grid in pixels.
    * **Dropping:** **Drop on** names the elements it may be dropped on (comma separated, `Slot*` for every name starting so; empty for any). **Centre on it** centres it there, and **Back if dropped elsewhere** returns it to where it was.
    * **Scripts:** `UI.DragStarted`, `UI.Dragging`, `UI.Dropped` and `UI.DroppedOn(entity)` (the element it landed on), `UI.Dragged`, and `UI.SetDraggable(entity, true)`.
    * **Placing by script:** `UI.SetPosition(entity, Input.MousePosition)` moves any sprite or screen text to a point of the screen in pixels; `UI.GetPosition`, `UI.GetSize`, `UI.Contains(entity, point)` and `UI.ElementAt(point)` read the screen, and `UI.GetOffset` / `UI.SetOffset` the Inspector's offset.
    * A click on it is the UI's, but scripts still see the mouse button: one that shoots on a click checks `UI.PointerOverButton` first.
  * **UI state machine component** (on a UI root entity): animated transitions between whole layouts of the UI elements under it.
    * **States:** each a named layout of the elements (the topmost under the machine; their children follow): every element's anchors, offset, size, pivot, rotation and scale, and an alpha (0: hidden in that state). An element a state has no pose for keeps its own layout there. A state can go on to a **Then** state by itself after a hold time: an intro, an attract loop.
    * **Transitions:** from a state (or any, `*`) to another, the first that matches; else the default. Each element moves from where it is drawn (also half way through another transition) to where the state has it, over a **Duration** with an **Easing**, starting a **Stagger** after the one before in an **Order**: in order, reverse, from the centre or random. Combo effects ride on top: an **Arc** (it swoops to the side of its path), **Spins** (whole turns), a **Pop** (a scale bump half way; negative shrinks) and a **Fade dip**. The **Style** list sets up combos: cascade pop, swoop, spin storm, elastic snap, bounce drop, soft fade.
    * **Driving the layouts:** in play mode from the game's start in its **Initial state**; in edit mode only once **Go** previews a state (**Stop** shows the elements' own layouts again). The elements' own layouts are what is edited: **Capture** makes them a state, **Apply to the elements** lays a state out on them to edit it. Step animations (UI animation) still play on top, and buttons are clicked where they are drawn.
    * **Triggers:** a button's **Go to state on click**, a state's **Then**, and scripts: `UI.SetState(entity, "Options")` (the machine on or above the entity), `UI.GetState(entity)`.
    * **Demo:** `Scenes/ui-demo.json` is a game menu over the cloth scene: a logo, a title, four buttons and Options and Credits panels. Its states are Hidden, Main, Options and Credits. Play starts Hidden, which goes on to Main: the intro, a cascade pop with an arc. Options swoops the buttons into a side column in reverse order. Credits is a spin storm in random order while the buttons tumble away. Back is an elastic snap from the centre. Play and Quit spin everything out, and the intro plays again.
  * **World UI canvas** (Create > UI > World Canvas, or World Canvas (billboard)): a UI in the 3D world.
    * **What it draws:** the UI elements under the canvas entity (sprites, texts, layouts, animations and buttons, exactly as on the screen) are laid out in the canvas's own pixels (Resolution). They are drawn on the CPU into its picture, again only when something on it changed.
    * **How it shows:** the picture is a panel of real geometry in the scene. It is lit, hidden behind what is in front of it, and seen in reflections, and its see-through parts are holes (alpha tested). **Glow** makes it give off light like a screen, and lights what is around it.
    * **Orientation:** it keeps its entity's orientation (front +Z), or turns to face the camera (**Billboard**).
    * **Buttons:** clicked where the mouse ray meets the panel. Within **Interact distance** of the camera they free the pointer outside edit mode.
  * **Cabin UI in my_yard:** both are children of the Cabin, so they move with it.
    * **Cabin sign:** a fixed bark-framed board in front of the house with "THE OLD CABIN", "BUILT IN 1887", a rocking leaf and a **REST HERE** button. The button pops up "YOU FEEL RESTED", which fades away again.
    * **Cabin marker:** a glowing billboard label, "CABIN" with a pulsing orb, bobbing above the roof.
  * **Sample in my_yard:** the "Game UI" entity holds an inventory panel with five item slots (icon and count) and a **DISCARD ALL** button. A click makes the items pop, spin and shrink away one after another, then the panel slides down and fades out. Starting or stopping play brings it back.
  * **Scripts:** `UI.SetText(entity, "Score: 10")` changes a text. Text on the screen changes at once; text in the world is rebuilt as geometry with the next scene rebuild.
  * **Mouse cursor** (Environment window > **Mouse cursor**, saved with the scene): the game's own pointer, an image from `Textures/` (a png with transparency) in place of the system's arrow.
    * **When:** while the game plays with the pointer free (UI buttons on the screen, or `Input.PointerFree`), and in a published game. Edit mode keeps the editor's pointers; **Preview over the scene** shows it there too while the mouse is over the scene.
    * **Settings:** the **Hotspot** (the pixel of the image that points, from its top left corner), the **Size** of its longer side in pixels, and **Scale with the UI** (the size is then at the UI canvas's resolution and follows the window like the UI).
    * **How it is drawn:** it is the system's own pointer (an SDL colour cursor made from the image, scaled once when it changes), so it moves at the mouse's rate, not the frame rate. Code: `Platform/MouseCursor`.
    * **Scripts:** `Cursor.Set("Textures/cursors/hand.png", hotspotX, hotspotY)` changes it, `Cursor.Reset()` goes back to the scene's, `Cursor.Visible = false` hides the pointer (it still points and clicks), and `Cursor.Image` tells the one in use. All of it is undone when play stops.
* **Time of day** (Environment window > **Time of day**, see [Time of day](#time-of-day)): the hour moves the sun along its real path. The sun turns golden low in the sky and red at the horizon, a dim blue moon lights the night, and the sky darkens after sunset through a warm dusk to a dark blue night. Time passes while the game plays; `Sky.Hour` and `Sky.IsNight` in scripts, and the `time_of_day` MCP tool.
* **Node materials** (Window > **Material Editor**, see [Node materials](#node-materials)): Unreal-like material graphs. Every input of a surface is a constant until a texture, noise, a parameter or maths is linked into it.
  * **Surfaces:** **Path Traced PBR** (base colour, opacity, metallic, roughness, specular, normal, emission, transmission, IOR, absorption, ambient occlusion), **Glass**, **Tinted Glass**, **Frosted Glass**, **Water**, **Metal** (measured gold, silver, copper, ...), **Mirror** (silvered: a sharp image, the sun and lamps included; rougher is misted), **Plastic**, **Emissive** and **Blend**.
  * **Using them:** a **Material** component gives a model (every slot, or one per slot) or a sphere node materials in place of its own. Drag a material from the Content Browser onto an object in the view or the Hierarchy to add one. Edits show live.
  * **Scripts and MCP:** `Entity.Material.SetScalar("Wear", 0.5f)`, `Materials.SetColor("Water", "Tint", ...)`; MCP tools to create, edit, assign and tune materials.
* **Particle effects** (Window > **Particle Editor**, see [Particle effects](#particle-effects)): **Create > Effects > <category> > <effect>**, or a **Particles** component on any entity.
  * **Built-in effects:** fire, campfire, bonfire, torch, candle, embers, explosion, smoke, steam, dust puff, dust motes, ash, snow, rain, falling leaves, magic, magic orbs, portal, healing aura, fireworks, confetti, fountain, bubbles, waterfall splash and sparks. Several are made of more than one emitter (a campfire is its flames, smoke and embers; a waterfall splash is its drops, fine spray, mist and foam spreading over the pool).
  * **Volumetric fire:** flames are a path traced emissive volume (a turbulent, flickering teardrop with licking tongues, glowing along each ray by a blackbody ramp), with flame sprites from a flipbook over it, smoke and embers.
  * **Custom emitters:** modules for emission (rate, bursts, cycles), shape, velocity, forces (gravity, drag, curl noise turbulence, vortex, attraction, wind), size and colour over life (curve and gradient editors), rendering (lit, glow, heat, liquid; billboard, stretched, flat, tumbling; flipbooks; soft alpha), collision and lights.
  * **Scripts and MCP:** `Entity.Particles.Burst(100)`, `Entity.Particles.Set("rate", 300f)`, `Effects.Spawn("Explosion", position)`; MCP tools to list, place, read, change, play, make and save effects.
  * **Simulation:** particles are simulated on the CPU. Each is a quad of real geometry in a simulated surface, with its structure rebuilt every frame and previous positions uploaded, so motion vectors and DLSS see them move.
  * **No hitch for new effects:** each scene rebuild reserves spare particle surfaces (76, for 128 to 4,096 particles, most of them small) and 64 dark lights. An emitter that appears later takes one at once, with no rebuild. That covers `Effects.Spawn`, effects placed from the editor or MCP, an emitter switched on, and one given another effect, look or sprite. Before, every spawn rebuilt the whole scene: a 1.5 s freeze each in the enchanted forest, three during the spell duel's cast. Switched off or destroyed, an emitter vanishes at once and hands its surface and lights back. When the spares run out while the game plays, an emitter takes the largest one left, with fewer particles, or waits for one (a rebuild only after 5 s of waiting). Before there were ten, and Hyperfox's four spells cast together needed about forty: with the orcs' glow (below) that was nine freezes of 1.5 s in 16 casts, now none (worst frame 66 ms). An emitter that fits no spare at all (rain's 9,000 particles) still rebuilds once. Short of spare lights, an emitter lights fewer of its particles until the next rebuild.
  * **Fire:** flame sprites (`Textures/particles/flame_sheet.png`, a 4x4 flipbook) rise with buoyancy and turbulence and are carried by the wind. Each glows by its own heat, cooling from white-yellow through orange and red to soot (`FireColor` in `Shaders/common.slang`). A flickering point light lights what is around.
  * **Magic:** sparks (`Textures/particles/spark.png`) swirl up around the entity in its colour and twinkle, with a point light in the colour.
  * **Magic orbs** (Create > Effects > Magic Orbs): glowing orbs (`Textures/particles/orb.png`) wander slowly over an area on currents of their own, with a breath of the scene's wind.
    * **Hover:** they float and bob over the ground, at half to one and a half times the hover height.
    * **Colour:** each orb is its own shade between two colours.
    * **Motes:** three in four particles are tiny motes that twinkle around them.
    * **Lights:** the first dozen orbs each carry a point light in their shade, so the ground and trees under them glow.
    * **Fading:** orbs fade in and out over 1.5 s and pulse gently.
    * **Brightness:** keep it low, about 2–6. Very bright colours are bleached toward white by the tone curve.
  * **Sparks** (Create > Effects > Sparks): bursts of glowing sparks.
    * **Bursts:** **Burst** particles at once, at random times, **Rate** times a second on average.
    * **Direction:** they fly out away from the entity (its +Z points away from a wall it is on), white hot fading to their colour.
    * **Motion:** they fall, are slowed by the air, and bounce off the ground.
  * **Rain** (Create > Effects > Rain): raindrops over an area around the camera, which the rain follows.
    * **Drops:** carried by the scene's wind, each drawn as a streak along its fall, as long as its fall in a 1/30 s exposure and turned to face the camera.
    * **Splashes:** drops splash where they land, on the ground or on the water.
    * **Wet scene:** while it rains, the scene gets wet (`camera.wetness`, `Shaders/closest_hit.slang`). Surfaces darken and turn glossy, tops most, walls some, undersides little, and the lake ripples with the drops. Afterwards it dries over tens of seconds.
    * **Ramp:** rain eases in and out when its entity is switched on and off. Particles in flight live on when an emitter is switched off, for any effect.
    * **Not handled:** rain is not stopped by roofs, so it falls through them, and covered surfaces get wet too.
  * **In my_yard:** a "Rain" entity, inactive. The cabin sign's REST HERE button switches it on for 10 seconds (**Switch on click**), in edit mode and play mode alike; another click while it rains starts the 10 seconds again.
  * **From a script:** `Scripts/RainOnClick.cs` shows the same done in C# (`UI.Clicked`, `Entity.Active`); scripts run in play mode only.
  * **Light emitting particles** (any effect; orbs have their own lights): each frame the **Lit particles** brightest particles each carry a point light in their colour and current brightness, at **Particle light** irradiance at 1 m. Sparks thus flash on the walls around them as each burst flares and dies.
  * **In my_yard:** "Wall sparks", parented to the Cabin by its front wall, bursts blue-white sparks whose lights flash on the logs, the door and the porch. It shows best at dusk; the 9 key dims the sky.
* **Cloth** (Create > Cloth, or the Cloth component): sheets of fabric simulated on the CPU (`Scene/Cloth.h`), in edit mode and play mode alike.
  * **Presets:** a textured **Curtain** (pinned along its top edge), a plain **Flag** (pinned along one side, fluttering in the wind), a plain **Sheet** (pinned nowhere: it falls and drapes over what is under it) and a textured, tearable **Net** (held at its four corners, lying flat).
  * **Look:** plain (its colour), or textured: an albedo image, with the normal, roughness, metallic and occlusion maps beside it found by their names (as `fabric_normal.png` beside `fabric_albedo.png`). **Tiling** repeats the image; **Alpha cutoff** makes its transparent parts holes (lace, mesh). `Textures/fabric/` holds a woven tartan set (albedo, normal, roughness). Colour, roughness and tiling change live; size, resolution and texture rebuild the scene once let go of.
  * **Shape:** **Size** in metres, **Resolution** segments across. It hangs down from its entity (the top edge's middle at the origin, in the entity's x-y plane), or lies **flat** (x-z, centred). **Pinned:** none, top edge, top corners, left edge or four corners; the pins follow the entity, so moving it drags the cloth.
  * **Simulation:** XPBD in fixed small steps (**Substeps** per 1/60 s). Stretch and shear come from the triangles' edges, bending from springs across each pair of triangles (**Softness**). **Weight** is in kg/m². Long range attachments keep a hanging cloth from sagging and stretching, however fine it is.
  * **Air and wind:** the air pushes on each particle by the way the cloth faces there (**Air drag**), so cloth falls softly and flutters, and the scene's wind (Environment > Wind towards, with its gusts) blows on it at **Wind** m/s.
  * **Collisions:** with the ground (terrain or ground plane), with **itself** (folds keep apart), and with physics shapes that are spheres, capsules or boxes (a sphere mesh's own sphere, a tree's trunk). A model's hull or triangle mesh is not used: give it a box. **Friction** holds it where it lies, on a slope gentler than its friction. In play mode the cloth pushes back on dynamic bodies, so a net slows the ball it catches.
  * **Tearing** (**Tearable**): an edge stretched past **Tears at** times its length splits the cloth there, across the pull, as woven cloth tears, so a tear runs on as the pull goes on. A heavy hit, a weight or a hard pull tears it; a piece torn free falls. A cloth settles for a second after it is made before it can tear.
  * **Mouse** (edit mode and play mode): **Alt + drag** takes hold of the cloth and pulls it (pull a tearable one hard and it tears); **Alt + Shift + drag** cuts it like a knife, along the way the mouse goes. **Reset** in the Inspector, and stopping play, make it whole again.
  * **Rendering:** each triangle has its own three vertices, so tearing changes only which particle each reads, and the buffers keep their size. Its acceleration structure is rebuilt every frame. Cloth is two sided, and casts shadows.
  * **Cost:** each cloth steps on a thread of its own; the Inspector shows its time. A 40 × 40 net with self collision takes about 6 ms a frame in Release (the Debug build is several times slower).
  * **Test scene:** `Scenes/cloth.json` (File > Open Scene..., or the content browser) has the curtain, the flag, a sheet that drapes a ball, and the net. Play (F5) drops a heavy ball into the net, which tears.
  * **Fire, magic and orbs** face the camera and cast no shadows (instance mask `INSTANCE_MASK_EFFECT`). Every ray still sees them, and bounce rays carry their glow.
  * **Falling leaves:** each leaf is a rigid plate in the scene's wind (Environment > Wind towards, at the emitter's wind speed, gusting).
    * **Force:** the air pushes the leaf along its normal with ½ ρ C<sub>N</sub> A<sub>projected</sub> \|u\|², where A<sub>projected</sub> = A \|n · û\| is its area facing the relative wind u. A little skin friction acts along it. Velocity follows F / m, with an areal density of 0.15 kg/m².
    * **Torque:** that push acts at the centre of pressure, upwind of the middle by up to a quarter of the leaf the more the flow runs along it, and at the middle when it meets the leaf head on. So the torque is in proportion to the projected area too. It turns the leaf with a plate's moments of inertia (gyroscopic term included), damped by the air, which gives fluttering and tumbling.
    * **Landing:** leaves land and lie on the ground, or float on water, until their life is over.
    * **Textures:** the albedo is `Textures/vahtera/vahtera_leaf.png` by default (its alpha cuts the leaf out). Normal, roughness, metallic and ambient occlusion maps in the same folder are used when their file names say so, for example `vahtera_leaf_normal.png` or `vahtera_leaf_roughness.png`.
  * **Settings:** max particles, rate, lifetime, size, speed, spread, start height, colour, brightness, wind and light.
* **Clutter (instanced grass, flowers, stones)** **Create > Clutter (grass)**, or add a **Clutter** component to any entity.
  * **What is scattered:** copies of any glTF model, or a generated tuft of grass blades (colour, height, blades per tuft).
  * **Where:** over the ground around the entity, on a jittered grid: area, density per m², seed, scale range, random turn, alignment to the ground's slope, a maximum slope, and sink.
  * **Where not:** never under water, meaning ground below a Water component's surface inside its rectangle.
  * **On terrain layer:** copies grow only where that layer is painted, thinning out where it fades. Grass follows the painted grass and leaves paths bare.
  * **Edge fade:** copies thin out toward the area's border, so patches have no hard edges and overlapping patches blend.
  * **In my_yard:** a valley-wide patch, 240 × 240 m at 1.6 per m², and a denser meadow near the default camera, 80 × 70 m at 6 per m². Both sit on the Grass layer, under the "Grass" entity. On an RTX 3070 Laptop on AC power, the frame took about 12.5 ms of GPU time with the grass.
  * **How it's instanced:** every copy is its own top-level instance of the one mesh, sharing its acceleration structure. 10,000 tufts of grass cost one tuft's memory. The grass blades are real geometry, not alpha-tested cards, so rays pass between them at full speed.
  * **Face the camera:** billboards. Each copy turns about its up axis every frame so its +Z faces the camera, for flat cards. In a path tracer, shadows and reflections also see them turned toward the camera.
  * **Sway:** copies within 80 m lean with the gusts of the scene's wind and flutter.
  * **Moving the entity:** the copies follow it, and half a second after it stops they are scattered again over the ground there. **Scatter again** does it by hand, for example after sculpting the terrain.
  * **Budget:** up to 98,304 top-level instances for all clutter; the top-level structure now holds 131,072.
  * **Saved:** with the scene, as `"clutter"` in the entity's components.
  * **Measured** in my_yard (laptop on battery): a 40 × 40 m grass patch at 6 tufts per m² (9,600 copies, about 1 M triangles traced) made the top-level build go from 0.2 to 0.7 ms. The trace time did not measurably change.
* **Behaviour trees (NPCs that act)** Add a **Behavior tree** component to any entity. While the game plays it acts by a tree of nodes, ticked every frame.
  * **Composites:** Sequence (carries on where it was), Selector (checks its earlier children every frame, so a higher-priority branch interrupts a running one), Parallel, Random selector.
  * **Decorators:** Inverter, Succeeder, Repeat, Repeat until fail, Cooldown, Time limit.
  * **Conditions:** Is near, Can see (range, field of view, and nothing solid in between while physics runs), Compare a blackboard value, Chance.
  * **Actions:** Wait, Move to (a point, an entity or a stored position), Patrol, Wander, Chase, Flee, Face, Animate (resumes the Animator's state machine afterwards), Animator parameter, Set value, Event, Log, Stop.
  * **Moving:** with a Nav Agent it walks planned paths around obstacles; without one, straight over the ground at the tree's speed and turn rate.
  * **Editor:** right-click a node to add children, wrap it, move, duplicate or delete it, and edit the selected node below. **Start from...** offers Guard, Wanderer and Coward trees. While playing, nodes are coloured by their last answer, and the viewport shows what each NPC is doing over its head. The selected NPC's patrol routes are drawn too.
  * **Shared trees:** **Save to file** writes `BehaviorTrees/*.bt.json`, which any number of NPCs can use.
  * **Scripts:** `Entity.Behavior` gets and sets blackboard values, reads `Active` and `IsDoing(name)`, and can enable or `Restart` the tree. Event nodes call `OnBehaviorEvent(name, detail)` on the entity's scripts.
  * **Saved:** as `"behaviorTree"` in the entity's components. **Test scene:** `Scenes/behavior_test.json`, with a guard that patrols, chases the walking player when it sees it and searches where it lost it; a villager that flees; and a dancer that greets the player and dances. `Scripts/BehaviorStatus.cs` shows what they do.
* **Flocks (birds, fish, herds following a leader)** **Create > Flock (birds)** makes a leader flying a loop, or add a **Flock** component to any entity.
  * **Members:** copies of a generated low-poly bird (colour, wingbeats) or of any glTF model (front +Z, up +Y), with a count, seed and scale range.
  * **Flocking:** the members steer as boids. Separation pushes them apart within their personal space, alignment turns them to their neighbours' heading, and cohesion draws them together. Neighbours are found on a grid, and the steering runs in parallel.
  * **The leader:** this entity, or any entity named in **Leader entity**. Move it however you like: with a path follower, a script, physics, a nav agent or the gizmo. The flock gathers **Distance behind** the leader at its speed, roams up to **Spread** around that point, and is pulled back hard beyond it. The leader can be drawn as a bigger member.
  * **Air or ground:** air flocks keep a height above the ground and bank into turns. Ground flocks (herds) walk on the ground and turn only about up.
  * **In the editor:** they move in edit mode too (around a still leader) unless **Move in the editor** is off. **Gather again** puts them back around the leader.
  * **Saved:** as `"flock"` in the entity's components. Like clutter, the copies are instances of one mesh and share the clutter instance budget.
* **Path follower (move along a spline)** Add a **Path follower** component to any entity.
  * **The path:** a Catmull-Rom spline through world-space points (closed loop, or open with loop / ping-pong / stop at the end), travelled at a constant speed from a start offset.
  * **Editing:** **Add point here** adds a point where the entity is now (move it with the gizmo, add, repeat), **Make a loop** puts points round a circle, and the selected entity's path is drawn in the viewport.
  * **Facing:** it turns to face the way it goes (front +Z, -Z, +X or -X) and banks into turns. **Follow the ground** keeps it a height above the ground.
  * **While playing:** it moves only while the game plays, and when play stops it is back where it was. Make it a flock's leader and the flock follows the path.
  * **Saved:** as `"pathFollower"` in the entity's components.
  * **Test scene:** `Scenes/flock_test.json`. A black flock of 60 follows its own leader round a closed loop, and a red flock of 35 follows a separate "Kite" entity flying an open ping-pong path.
* **Leaves & Opacity Micromaps** The tree carries alpha tested leaf cards. Opacity micromaps (`VK_EXT_opacity_micromap`)
  resolve most of each leaf's cutout in hardware; an any-hit shader alpha tests the rest.
* **Tree Editor** Add, duplicate and remove trees while the scene renders, and change everything about each one: shape,
  randomness, a spline cross-section for the trunk, a spline curve for its centre line, leaves, wind, and each tree's
  own textures. Built with Dear ImGui.
* **Scene Editing** Click an object to select it, then move, rotate or scale it with gizmos while the image keeps
  path tracing. Moved objects carry their lights along and get motion vectors, so the denoisers follow them.
* **3D model generation (plugin)** A textured model from a description or from images of it, with TRELLIS.2 on your own
  graphics card. See *Plugins: generating 3D models* below.
* **Speech generation (plugin)** What a character says, in a voice you describe, with Qwen3-TTS 1.7B VoiceDesign on your own
  computer. See *Plugins: generating speech* below.
* **Real-time at 4K** 60 fps in 4K fullscreen with the default scene: about 4 ms of GPU time per frame on an RTX 5090
  (DLSS Quality, 1440p path tracing, ~4 M displaced triangles). See *Performance* below.

---

## 🔧 Building

**Requirements**

* Windows, Visual Studio 2022 (v143 toolset, C++20)
* [Vulkan SDK](https://vulkan.lunarg.com/) 1.4+ installed with the **SDL2** and **GLM** components. The project locates
  everything (headers, libraries and the `slangc` shader compiler) through the `VULKAN_SDK` environment variable that the installer sets.
* A GPU with hardware ray tracing (`VK_KHR_ray_tracing_pipeline`) and mesh shader (`VK_EXT_mesh_shader`) support.

**Steps**

1. Open `FoxVulkanPathTracer.sln` and select the `x64` platform (`Debug` or `Release`).
2. Build. The Slang shaders in `FoxVulkanPathTracer/Shaders` are compiled to SPIR-V as part of the build
   (`Shaders/compile_shaders_slang.bat` does the same by hand).
3. Run from Visual Studio. Assets are loaded relative to the project directory (`FoxVulkanPathTracer/`),
   which is the default debugger working directory (the engine's own folder, with the demo scenes; a game of its own
   lives in a project folder of its own: see [Projects](#projects)). `SDL2.dll` is picked up from the Vulkan SDK's `Bin` folder on `PATH`.

`Debug` builds enable the Vulkan validation layers and print warnings and errors to the console.

Dear ImGui 1.93.0 (MIT license) is included in `ThirdParty/imgui`: only the files the build uses, the core and the
SDL2 and Vulkan backends.

**Optional: DLSS Ray Reconstruction**

The DLSS denoiser is compiled in automatically when NVIDIA's DLSS SDK is found in `ThirdParty/DLSS` next to the solution:

```bash
git clone --depth 1 --branch v310.9.16 https://github.com/NVIDIA/DLSS.git ThirdParty/DLSS
```

The SDK is not part of this repository (it is listed in `.gitignore`) and is covered by NVIDIA's own license (`ThirdParty/DLSS/LICENSE.txt`).
The build copies `nvngx_dlssd.dll` next to the executable. At runtime it needs an RTX GPU and a current driver;
if DLSS is unavailable the renderer says so on the console and starts with SVGF instead. If the driver refuses DLSS
at one resolution only (it can, when video memory runs short), SVGF stands in until the resolution or upscaling
changes, or DLSS is picked again from **Render > Denoiser**: then DLSS is tried again and comes back if it works.

### Splash screen

While the engine starts, a splash screen shows the Fox Engine logo (`Textures/Fox Engine Logo.png`), a line saying what
is loading (a model, its displacement, the trees' level of detail, the pipelines) and a moving bar. It is a window of its
own on a thread of its own (`Platform/Splash.cpp`, Windows), so it keeps drawing while the main thread loads. The main
window stays hidden until loading is done, and the splash fades out once the first frame is drawn. It never takes the
focus (clicks go through it), so the game's window keeps the keyboard and a fullscreen game is not minimized by a click.

The editor matches it (`Editor/EditorTheme.cpp`): the splash's deep navy for panels, the logo's blue glow for what is
hovered and selected, the orange of its letters for check marks, active sliders and tab underlines, rounded corners, and
Segoe UI as on the splash (ImGui's own font where Segoe UI is missing).

### Surface detail

A model's or shape's mesh can be refined in the Inspector, under Mesh > **Surface detail** (`Graphics/Geometry/Displacement.h`,
`SurfaceDetail`). The result is real geometry: silhouettes, shadows and reflections show it.

* **Subdivisions** (0 to 8): each one splits every triangle in four. A model stops early where all its meshes together would
  pass 4 million triangles.
* **Smoothing** (0 to 1): 0 keeps the new points on the flat triangles. 1 rounds the surface off as a subdivision surface
  does (Loop subdivision): a cube becomes a rounded cube a little smaller than it, and hard edges round and shade round too.
  An open edge (a plane's border) keeps its line.
* **Height map** and **Strength (m)**: every vertex then moves along its normal by an image (white is high), from the lowest to
  the highest point by Strength. A negative strength inverts it. **Midlevel** is the value that stays on the surface (0 only
  pushes out), and **Tiling** repeats the map over the texture coordinates.
  * Without a height map, a model's heights are reconstructed from its own normal maps.
  * A shape needs a height map to be displaced. A tiled shape's map follows its tiles.
  * The map is read at a resolution matching the vertex spacing, so a coarse mesh gets a blurred relief: subdivide more for finer
    detail.
* **Seams stay closed:** copies of a vertex (along UV seams and hard edges) move together, by the average of their heights.
  A model part's open border stays where it is, so parts that meet stay joined.
* **Bake into a model file** writes the result as a new `.glb` in the project's `Models/Baked/` (named after the model or the entity,
  numbered when taken), then the entity uses it with no detail of its own.
  * The relief is then part of the model and loads at once.
  * Its materials, textures, nodes and animations are kept; a shape's material (colour, roughness, metal, glass, glow and its
    emissive map) goes into the file.
  * A baked model can get detail again and be baked again, for detail on detail. Only the new geometry is written.
* **Not displaced:** the skinned and morphing parts of a model, and meshes in compressed files (Draco, meshopt), which cannot be
  baked. A model's physics shape is taken from it without the detail (baked, from the baked file).
* While Surface detail is on, a model is detailed each time it loads (a few seconds for large ones). The scene file keeps the
  settings (`"detail": { "iterations", "smoothing", "strength", "heightMap", "midlevel", "tiling" }` in the mesh).
* **MCP:** `set_component` with the mesh's `detail`, and `bake_surface_detail`.

### Displacement mapping

Displacement is applied while a model loads (`Graphics/Geometry/Displacement.h`) and is switched on per model (`"displacement": true` in
the scene file, or the *Displacement from normal maps* checkbox when adding a model); height map files are assigned in
`MainRayTracingScene::LoadModel`. The glTF format has no displacement map slot, so the height source of each material is:

1. **A height map file**, assigned by glTF material name:
   ```cpp
   settings.heightMaps["stone_walls.003"] = { "Textures/stone_walls_height.png", 0.05f /* depth in meters */, 0.5f /* midlevel */ };
   ```
2. **Otherwise its normal map**: the relief the normal map describes is reconstructed by integrating its slopes
   (Frankot–Chellappa, in the frequency domain). This is what the cabin uses, as its file ships without height maps.

Main settings:

| Setting | Default | Meaning |
| --- | --- | --- |
| `targetEdgeLength` | 0.03 | Finest triangle edge length in meters |
| `maxTriangles` | 4 000 000 | Budget for the displaced surfaces of one model. It goes where it buys the most visible relief |
| `derivedStrength` | 1.0 | Multiplier for reconstructed heights (1 = what the normal map describes) |
| `derivedMaxHeight` | 0.06 | Cap for reconstructed heights in meters |

More triangles give finer relief but cost load time (about 3.5 s for the cabin's 4 M) and memory; the frame rate hardly
changes (8 M triangles trace within ~0.1 ms of 4 M). Heights are prefiltered to the triangle size, so a coarse
tessellation shows smooth large-scale relief instead of noise.

### Render pipelines: real-time path tracing and the hybrid path tracer

Two pipelines render the same scene with the same materials and lights (**Render > Pipeline**, saved to
`Settings/Render.json` as `"pipeline"`):

* **Real-time path-tracing** (the default): every ray is traced, the camera's too. One ray generation shader traces,
  shades and bounces each path (a megakernel), then DLSS Ray Reconstruction (or SVGF) denoises and upscales.
* **Hybrid Path Tracer**: the first hit of each pixel is rasterized, Nanite style. Lights, shadows and bounces are
  still traced, and the first bounce first looks in the previous frame's image (screen traces, Lumen style).

**The raster: Nanite-style first hits** (`Graphics/Vulkan/Raytracing/HybridRasterPass`, `Shaders/hybrid_*.slang`):

* **Clusters:** every bottom level structure's submeshes are cut into clusters of up to 128 triangles, each with a
  bounding sphere (`RayTracingScene::MakeRasterContent`). This happens again whenever the scene's instances or
  structures change.
* **Instance and cluster culling, on the GPU:**
  * Instances outside the view frustum go first, then each remaining cluster is tested against the frustum.
  * Trees use cluster level of detail. The raster makes its own cut through their cluster graph for its own pixels
    (the rays' cut is chosen for the display's pixels), so trees cost far fewer triangles. The two cuts are less than
    a render pixel apart in error.
* **Two-pass occlusion culling:**
  * **Phase 1** tests clusters against the previous frame's depth pyramid (HiZ), using where each cluster was then.
    What was visible is drawn. What was hidden becomes a candidate.
  * **Phase 2** tests the candidates against the depth pyramid of what phase 1 drew, and draws whatever came into view.
* **Visibility buffer:** each pixel stores only which cluster and which triangle it sees, with reversed depth.
  * **Draws:** visible clusters go into buckets by size (up to 32, 64, 128 or 256 triangles). Each bucket is one
    instanced indirect draw, so a frame is 16 draws instead of hundreds of thousands.
  * **Vertices:** the vertex shader reads the scene's own index and vertex buffers, the very data the rays hit.
  * **Alpha:** alpha tested clusters (leaves) test alpha as the rays' any-hit shader does.
* **Software rasterizer:** clusters narrower than 32 pixels on screen are rasterized in a compute shader instead of by
  the hardware. Their triangles are a pixel or so, and hardware triangle setup and shading of 2×2 pixel quads are
  wasted on them.
  * Each thread covers one triangle's pixel centres. It keeps the nearest with a 64-bit atomic max: depth in the high
    32 bits, cluster and triangle in the low 32.
  * A resolve merges the result with the hardware's visibility buffer, by depth.
* **Shading:** the path tracer reads the visibility buffer, meets the pixel's jittered camera ray with that triangle,
  and describes the surface with the same function as the closest hit shader (`Shaders/surface.slang`). The G-buffer,
  motion vectors, picking and everything after are the same as in real-time path tracing.

**Screen traces: the Lumen-style bounce.** The bounce from each first hit marches through this frame's depth (24 steps
in screen space). Where it goes behind a surface there, it takes that surface's light from the previous frame's
denoised image, reprojected to where the point was, and the path ends. Rays that leave the screen, pass behind
everything or reach a light (emissive surfaces are already counted by light sampling) are traced instead. The light
it takes carries that pixel's own bounces too, so light keeps bouncing over the frames.

**Options** (**Render > Pipeline**, saved to `Settings/Render.json`): `screenTraces`, `occlusionCulling`, `rasterLod`
(the trees' own cut for the raster) and `softwareRaster`, all on by default.

**What it shows:**
* **GPU Profiler sections:** **raster setup**, **cull**, **cull trees**, **raster** (phase 1, hardware and software)
  and **occlusion** (pyramid, phase 2, pyramid).
* **Hybrid raster section** of the window: triangles rasterized (and of them in software), clusters drawn in each
  phase, clusters tested, outside the view and hidden.
* **Console:** the same as a `[Hybrid]` line.

**Measured** on an RTX 3070 Laptop GPU (Performance preset, 427×280 rendered, DLSS to 1280×840):

| Scene | Real-time: trace | Hybrid: cull + raster + occlusion, trace (screen traces on / off) |
| --- | --- | --- |
| my_yard (32 000 instances in view, trees and grass) | 8.7 ms | 7.5 ms + 9.0 ms / 7.8 ms + 7.7 ms |
| cloth test scene | 0.7 ms | 0.1 ms + 2.0 ms / 0.1 ms + 1.0 ms |

What the raster optimizations did on my_yard:
* **Level of detail:** the raster's own tree cut took it from 34 to 22 million triangles.
* **Buckets:** 230 000 draws became 16.
* **Software rasterizer:** 19.6 million of the 22 million triangles now go through it, and the raster went from
  13 ms to about 4.5 ms.

Even so, on this GPU the hardware ray tracer is the faster pipeline for these scenes. Camera rays cost it very little,
thanks to opacity micromaps and shader execution reordering. Screen traces cost more than the rays they save here: a
hardware ray in a simple scene is cheaper than a 24 step march. The hybrid pipeline pays off where tracing is
expensive, on GPUs with slower ray tracing, or for many paths per pixel.

**Not handled:**
* Only trees have level of detail: other meshes are drawn in full, every cluster that passes.
* Clusters are not culled by facing: the path tracer shows both sides of every surface.
* Vertices that move (skinned without cluster level of detail, simulated cloth, water and particles, sculpted terrain)
  have no bounds of their own, so they are drawn whenever their instance is.
* The raster's buffers take about 100 MB of video memory even in real-time path tracing (the path tracer's
  descriptors always point at them).
* Screen traces see only the previous frame's view-dependent image, and nothing off screen.

### Performance

**Render presets** (**Render > Preset**, saved to `Settings/Render.json`) set how hard the path tracer works:

| Preset | Resolution | Bounces | Frame rate | Wind level of detail |
| --- | --- | --- | --- | --- |
| Quality | Native (Quality upscaling at 4K and above) | 4 | As vsync allows | Off |
| Balanced | DLSS Balanced (58 % of the display's width and height) | 3 | 60 fps at most | On |
| Performance | DLSS Performance (50 %) | 2 | 40 fps at most | On |
| Laptop 30 fps | DLSS Performance (50 %); Ultra Performance (33 %) above 1200 display lines | 2 | 30 fps at most | On |
| Laptop 25 fps | DLSS Ultra Performance (33 %) | 1 | 25 fps at most | On |

* **Texture compression** Textures from files and models are compressed to BC7 as they load, on the GPU
  (`Graphics/Vulkan/TextureCompressor`, `Shaders/bc7_compress.slang`; about 15 ms for a 2048 x 2048 one): a quarter of the
  memory, so a 4096 x 4096 one takes 21 MiB instead of 85, and an 8192 x 8192 one 85 instead of 341. Files are not
  changed. Left as they are: images under 512 texels (most of the UI), textures written while running (terrain blend
  maps, canvases, node materials) and those that would lose too much (under 35 dB: normal maps of pure noise). **Render >
  Compress Textures** (`"compressTextures"` in `Settings/Render.json`, on by default) turns it off, for all textures from
  the next start. The Statistics window shows how much it saves; `FOX_TEXTURE_CHECK=1` prints each texture's loss.
* **Texture quality** (**Render > Texture Quality**, `"textureQuality"` in `Settings/Render.json`): how many texels across
  the textures of files and models may have: Low 512, Medium 1024, High 2048, Very High 4096, Ultra High as they are (8K
  where there are such). Larger ones lose their top levels as they load, on the GPU; files are not changed. Lowering it works
  at once; raising it reads the ones that are too small again, at once in a world and else when the next scene loads.
  Node materials are baked at that size too (2048 at most). Pictures of the game's UI keep their size.
  * **Scripts:** `Graphics.TextureQuality` reads and sets it (kept in the settings, a published game's too), for a settings
    menu. `Graphics.VideoMegabytes`, `UsedMegabytes` and `TextureMegabytes` are the GPU's memory, what the game uses and its
    textures. `Graphics.SceneMegabytes(scene, quality)` and `SceneTextureMegabytes` tell what a scene that is not loaded
    takes at a quality: the engine measures it a few seconds into playing it, once a script has asked, and keeps it in
    `Settings/VideoMemory.json` (published with the game); -1 before that. `UI.SetSize(entity, size)` fills a bar.
* **The game's own quality:** a settings menu need not offer the engine's presets. `Graphics.Resolution` (Ultra Performance
  to Native), `LightBounces`, `FrameLimit` and `DetailedWater` are the game's own once a script sets one of them: the game
  plays with them (in the editor while it plays; stopped, the editor's preset is back), and they are kept in
  `Settings/Render.json` (`"game"`), which publishing leaves out. `Graphics.HasOwnQuality` is false on a first start.
  * **What fits:** `Graphics.Fits(scene, textures, resolution)` tells whether a scene fits in the video memory the system
    gives the game now (`AvailableMegabytes`), before it is loaded: its world and textures as measured when it was played, the
    render images and the denoiser worked out for the resolution. `SceneMegabytes(scene, textures, resolution)` is how much.
  * **When it does not fit after all**, the renderer makes do as below, the resolution that fitted becomes the game's, and
    `TexturesWereLowered` and `ResolutionWasLowered` say so until `ForgetLowered()`. `Lighter` tells of battery and heat.
  * **On a smaller card:** the environment variable `FOX_VIDEO_MEMORY=4096` makes the engine behave as if the GPU had that
    many MiB, to see what players with less get.
  * Only the denoiser in use has images. At 1920x1260 and Native that is 185 MiB less than all three; changing the denoiser
    takes a moment. DLSS keeps the memory of the finest resolution it had; it is taken back while the next scene loads.
* **Video memory** A detailed scene can still fill it. Then Windows pages to system memory and every frame takes many times as long, or
  the driver refuses what the renderer needs. So textures get at most 45 % of the GPU's memory: past that, the largest
  are halved (each loses its sharpest mip level, copied on the GPU; none below 2048 texels across) and the console says
  so. If a resolution's images still do not fit, or leave under 192 MiB of the driver's budget free, textures give
  back more (down to 12 %), and only then the resolution steps down (Native, Quality, Balanced...). The renderer never
  stops for lack of memory. Hyperfox's visual target scene on an 8 GB RTX 3070 Laptop: 4645 MiB of textures, which
  crashed the Quality preset at 2560x1600; halved to 2661 MiB, Quality rendered at Native in 72 ms instead of 290.
  Compressed, they take 1376 MiB, and none is halved.

* **Lighter on battery** (**Render > Lighter on Battery**, on by default; `"lighterOnBattery"` in `Settings/Render.json`):
  unplugged, a laptop's GPU is held to a fraction of its power and memory speed (an RTX 3070 Laptop: 40 W instead of
  115, its memory at 810 MHz instead of 7001), and the same picture takes 6 times as long. For as long as a laptop or
  mid-range GPU runs on battery, the preset is turned down: the image is made at most 720 lines high and stretched to
  the window, with DLSS Performance (or the preset's own, if lower), at most 2 bounces, 60 fps at most and the wind's
  level of detail. Plugged in or out, it changes within 2 seconds. The falling ball scene on battery, in Balanced:
  20 -> 52 fps at 1920x1080, 11 -> 49 at 2560x1500.
* **Lighter when hot** (**Render > Lighter When Hot**, on by default; `"lighterWhenHot"` in `Settings/Render.json`):
  at its 87 °C limit, an RTX 3070 Laptop's driver drops the memory clock to 810 MHz for seconds, and a 37 ms frame takes
  207 ms. On a laptop or mid-range GPU with a frame-capped preset, when a frame takes the GPU over 75 % of its time for
  4 seconds, the preset goes down a step: one bounce less, then five sixths of the frame rate, then the next lower
  resolution. After a sudden stall, all the way. With room to spare it goes back up.
* **Laptop 30 fps and Laptop 25 fps** are for keeping a laptop cool and quiet: the GPU rests for a larger part of
  each frame. Laptop 25 fps also renders a ninth of the pixels and traces one bounce.
* **CPU time:** `FOX_CPU_PROFILE=1` prints where each frame's CPU time goes (UI, scene update, command recording) every
  2 seconds. In my_yard the UI used to take 86 ms a frame (10 fps whatever the GPU did): every text read its font
  file again each frame, and the world canvases were drawn pixel by pixel on the main thread. Fonts now stay loaded,
  and canvas pictures are drawn on other threads, a row span at a time, and uploaded a frame later.
  The enchanted forest took about 20 ms of CPU time a frame on a Ryzen 7 5800H and now takes about 6 ms: the water
  is read back from memory the CPU caches, particles and swaying grass are worked out on several threads
  (`Core/Parallel.h`, `ParallelRanges`: threads kept for the frame's work), only particles that show are uploaded, and
  only lights that changed are worked out again.
* **Auto** (the default) picks **Balanced** on laptop GPUs (a name with "Laptop"), integrated GPUs and GPUs with less
  than 10 GB of their own memory, and **Quality** on the others.
* **The frame cap** keeps a laptop's GPU cooler, so it keeps its clocks: uncapped, an RTX 3070 Laptop reached 86 °C
  and fell to 210 MHz, and every pass took two to three times longer. Performance caps at 40 fps so the GPU rests
  between frames even in heavy scenes (my_yard needs about 15 ms per frame there).
* **Wind level of detail**:
  * **How often a tree mesh gets new wind** depends on its size on screen, measured at its nearest instance:
    * every frame from 600 pixels;
    * every 2nd frame from 150;
    * every 4th frame from 40;
    * never below that: it stands still. A growing tree never stands still.
  * **Skipped frames:** the time a tree missed is added at its next update, since the springs split it into small steps. In between, the tree keeps its shape and reports no motion, so the denoiser doesn't smear it.
  * **Cost:** the skinning shader now writes only what changes, not whole vertices, and doesn't write the refit input for cluster-traced trees.
  * **Measured** in my_yard, with the laptop on battery at the same 40 W cap before and after: skinning went from 22.5 ms to 12.8 ms.
  * **GPU Profiler:** the "Trees in the wind" row shows how many tree meshes are at each rate.
* **Picking a resolution by hand** (`U`) overrides the preset's until a preset is chosen again.

On an RTX 3070 Laptop at 1280 x 840 (default scene, DLSS Ray Reconstruction, GPU time per frame):

| Preset | Trace | Denoise | Frame |
| --- | --- | --- | --- |
| Quality | 7.9-8.5 ms | 11.5-11.7 ms | 21.1-21.6 ms |
| Balanced (Auto there) | 2.1 ms | 3.1 ms | 6.1 ms |
| Performance | 1.8 ms | 3.1 ms | 5.8 ms |

Balanced looks nearly the same as Quality there (the finest leaves a little softer), at less than a third of the
cost. Performance gains little more, because DLSS takes about the same time below that size.


Measured in 4K fullscreen on an RTX 5090 (default scene, DLSS Ray Reconstruction, 1 path per pixel):

| Upscaling mode (`U`) | Render resolution | GPU time | Uncapped frame rate |
| --- | --- | --- | --- |
| Native | 3840×2160 | 8.6 ms | ~116 fps |
| **Quality** (default at 4K) | 2560×1440 | 4.4 ms | ~225 fps |
| Performance | 1920×1080 | 2.9 ms | ~340 fps |

What makes it fast:

* **Scene data in video memory.** Vertices, indices, materials, lights and the environment sampling table are uploaded
  to device-local buffers. Every ray hit reads them; from host-visible memory (system RAM, over PCIe) the trace was ~15× slower.
* **Shader execution reordering** (`VK_NV_ray_tracing_invocation_reorder`, RTX 40 series and newer): bounce rays are
  regrouped by what they hit before shading (`raygen_ser.spv`, chosen automatically; other GPUs use `raygen.spv`). ~15% faster tracing.
* **Frame pacing.** Each frame is two submits: tracing and denoising start at once, and only tone mapping waits for a
  swapchain image. Fullscreen is exclusive, which bypasses the desktop compositor (in a borderless window Windows
  dropped every few frames even with GPU time to spare).
* **Path tracer**: one shadow ray per bounce, inline ray queries for shadows, the primary hit reused by the G-buffer and
  the path, four bounces with Russian roulette, instanced acceleration structures.

The window title shows the GPU time per pass (trace, denoise, tone map). With vsync on (the default) the frame rate is
capped at the display's refresh rate; press `V` to turn vsync off and see the real throughput.

### Grid culling

**Environment window > Culling grid** (saved with the scene; `Scene/Raytracing/RaytracingSceneCulling.cpp`) lays a grid of cells over the XZ plane. While **Cull by grid** is on, only the objects whose bounds overlap a cell in use are in the top level acceleration structure. The rest leave it in that frame: rays do not see them, and they cast no shadows and show in no reflections. Big scenes trace faster. **Cells in use** picks which cells count:

* **Camera's view:** the cells the view passes through, out to the **View distance**, plus **Margin** cells round them.
* **Player's cell:** the cell the **Player entity** (by name, default `Player`) stands in, on the XZ plane whatever its height, plus **Neighbours** cells on each side: 1 keeps the 3 x 3 cells round it, 2 the 5 x 5. If no entity has that name, the camera's cell is used. Small cells keep only the player's surroundings; large cells keep almost everything.

**In the editor** only the content near the camera is kept, so a huge scene is as smooth to work in as a small one (**Editor: only near the camera**, on by default). A cell farther from the camera's x and z than the **Editor distance** (150 m) is left out whole: fly closer to see it. This holds in both modes: with Player's cell the editor shows what is round the camera, not round the player. The game keeps its own cells while it plays.

**Show frame times** writes the milliseconds over the editor's view: the GPU's (whole and by section), the CPU's (its work, without waiting for the GPU or the display) and what the grid keeps. Scripts read the same numbers with `Profiler.GpuMilliseconds(section)` and `Profiler.CpuMilliseconds(section)`; `Scripts/PerformanceHud.cs` shows them in a game.

**Show cells** draws the grid over the ground in edit mode (cells in use filled), and **Fit to scene** places the grid round every entity with a mesh at a chosen cell size.

`Scenes/labyrinth.json` shows the Player's cell mode: a 15 x 15 maze of wall blocks (`Models/Labyrinth/wall_block.glb`), with a mannequin walking its route (`Scripts/MazeWalker.cs`) and a camera looking straight down. With 4 m cells (one corridor) only the walls next to the player are there, and they follow it as it walks. With 40 m cells the whole maze stays.

`Scenes/grid_cull_forest.json` shows the Camera's view mode in a game: a fox seen from above in a forest of 1,700 trees and 24,000 tufts of grass (click: walk, double click: run), with 8 m cells. `Scripts/GridCullHud.cs` shows the cells in use and what the structures cost; keys `1`-`6` change the cell size, `0` turns the grid off and on, `8` / `9` change the margin and `H` hides the text.

`Scenes/alpine_valley.json` is the big one: a 512 m valley round a lake, its terrain split into 256 patches of 32,768 triangles (2049 x 2049 heights with the ground textures' relief in them, and the five patches by the first view refined to 524,288 each), 4,200 trees and 84,000 tufts of grass, flowers, ferns and rocks, with a grid cell per patch. The frame times show in the editor; press `F5` for a camera flight round the lake with `PerformanceHud` (`G` turns the grid off and on, `8` / `9` change the margin, `H` hides the text). It needs about 6 GB of GPU memory.

**Scripts:** `CullingGrid.Enabled`, `CellSize`, `Margin` and `ViewDistance` change the grid (undone when play stops); `CellsInUse`, `InstancesKept`, `InstancesCulled` and `Milliseconds` (CPU) tell what it did. `Profiler.GpuMilliseconds("tlas")` gives the GPU time of a section of the frame.

### Node materials

Materials made of nodes, like Unreal's material editor: **Window > Material Editor**. A material is a file under `Materials/` (`.foxmat`, JSON): a graph whose **Material Output** is fed by a surface node. Code: `Scene/Materials/` (graph, compiler, library), `Editor/MaterialEditor`, `Scene/Raytracing/MainRayTracingSceneMaterials.cpp`.

* **The editor:** material files on the left (**Create** makes one from a template), the graph in the middle, and on the right the selected node's values or, with nothing selected, what the material compiles into.
  * **Canvas:** right click adds a node (type to search), drag from pin to pin to link, drag from a linked input to move its link, and drop a link on empty space to add a node already linked. Alt + click breaks a pin's links. Middle or right drag pans, the wheel zooms, **F** frames, **Delete** removes, **Ctrl+D** duplicates.
  * **Live:** everything using the material changes as you edit. **Save** writes the file, **Revert** reads it again. **Apply to selected** gives the selected model or sphere the material; **Preview sphere** adds a sphere with it.
* **Nodes:**
  * **Inputs:** Constant, Color, Scalar Parameter, Color Parameter, Texture Coordinate.
  * **Textures:** Texture Sample (colour, linear or normal map, tiling), Noise, Checker.
  * **Math:** add, subtract, multiply, divide, lerp, one minus, power, clamp, remap, min, max, abs.
  * **Utility:** desaturate, make / break colour, normal from height, blend normals.
  * **Surfaces:** Path Traced PBR, Glass, Tinted Glass, Frosted Glass, Water, Metal, Mirror, Plastic, Emissive, Blend.
  * **Material Output:** **UV scroll** slides every texture of the material over the surface (UV per second along u and v): flowing water, lava, conveyor belts. The scene moves it on every frame.
  * **Pins:** an unlinked input uses the value typed into the node, so base colour, roughness, metallic and the rest are constants or textures alike. Float, colour and vector pins convert into each other.
* **Templates:** PBR, textured PBR, glass, tinted glass, frosted glass, water (noise made into wave normals), brushed steel, gold, mirror, plastic, emissive, diamond and ice.
* **How it renders:** the path tracer has one material model, so a graph is compiled into it, not into a shader.
  * **Constants:** what does not vary over the surface (constants, parameters, maths on them) is folded into the material's factors.
  * **Baking:** what does vary (textures, noise, maths on them) is evaluated per texel on the CPU, on every core, and baked into textures: base colour with opacity, packed occlusion / roughness / metallic, normal, and emission.
  * **Files as they are:** a channel fed straight by a texture file uses the file itself.
  * **Tiling:** textures tiled alike are baked over one tile and repeated, so tiling costs no resolution.
  * **One value per material:** transmission, IOR and absorption take the value at the texture's middle; the editor says when that happens.
* **Material component:** a model's material slots (or a sphere's one) take node materials.
  * **Slots:** one material for every slot, or one per slot, each left empty to keep the model's own.
  * **Parameters:** values for the materials' **Scalar / Color Parameter** nodes, for this entity alone; it then gets copies of the materials of its own.
  * **Shared meshes:** other placements of the same model keep their own materials.
  * **Live updates:** edits to the graph, its parameters and the component are written into the material buffer at once. Only a change between opaque and glass, alpha testing or emission rebuilds the scene.
  * **Rigged models:** glass on a rigged model is drawn opaque, as their own glass is.
* **Scripts:**
  * **One entity:** `Entity.Material.Assign("Glass")` (or `Assign("Gold", slot)`), `SetScalar(name, value)`, `SetColor(name, color)`, `GetScalar`, `ResetParameter`, `Enabled`, `SlotCount` and `File(slot)`.
  * **Everything using a material:** `Materials.SetScalar("Water", "Clarity", 4.0f)` and `Materials.SetColor(...)`.
  * **Play:** changes made while playing are undone when play stops.
* **MCP:**
  * **Reading:** `list_materials`, `list_material_nodes` (every node type with its pins and settings) and `get_material` (the graph and what it compiles into).
  * **Making and editing:** `create_material` (from a template), `edit_material` (add, remove, connect, disconnect, set values and move nodes, all or nothing) and `set_material_graph`.
  * **Using:** `assign_material`, `set_material_parameter` (for an entity or for a whole material) and `open_material_editor`.

### Particle effects

Particle effects are made in the **Particle Editor** (**Window > Particle Editor**). An effect is one emitter, or several under one entity at their own offsets. An effect saved from the editor is a file under `Effects/` (`.foxfx`, JSON) and shows in the library and in **Create > Effects** beside the built-in ones. Code: `Scene/Particles/ParticleEffects` (built-in effects, files), `Scene/Raytracing/MainRayTracingSceneParticles.cpp` (simulation, flame volumes), `Editor/ParticleEditor`.

* **The editor:**
  * **Library:** the built-in effects by category, the effect files and the emitters in the scene, with a search box. Clicking one places it in front of the camera, or edits the one in the scene.
  * **Effect:** play, pause, restart, burst and simulation speed. Below them, the emitters with their particle counts: switch each on or off, add one (blank or from a built-in effect), duplicate or remove it, and save the effect or copy its JSON.
  * **Modules:** the selected emitter's settings, each section folding away. Sections cover emission, shape, velocity, forces, lifetime and size (a curve), colour (a gradient), rendering, collision and lights.
* **Emitters:**
  * **Emission:** a rate, bursts, a cycle (delay, duration, loop and the wait between loops), and bursts over an area (fireworks shells).
  * **Shape:** point, sphere, box, disc, ring or cone, from the surface or the inside, with a direction, a cone angle and an outward (radial) push. **Around the camera** keeps weather around the viewer.
  * **Forces:** gravity, drag towards the scene's wind, curl noise turbulence (divergence free, so swirls without bunching), a vortex around the emitter's axis, attraction to its centre, and spin.
  * **Over life:** size from a curve, colour and opacity from a gradient, a random hue per burst, colour variation, and flicker.
  * **Looks:** **Lit** (shaded by the scene: smoke, snow, confetti), **Glow** (emits in its colour: sparks, magic), **Heat** (glows by a blackbody ramp and cools: flames, embers), **Liquid** (water drops, bubbles).
  * **Rendering:** billboards, stretched along their motion (rain, sparks), flat (shockwaves, landed flakes) or tumbling (leaves, confetti, ash). Flipbooks play over the particle's life, or loop. Particles can cast shadows.
  * **Soft alpha:** the opacity is stochastic: each ray passes with the probability the sprite and the particle let it, so smoke and snow fade softly and the denoiser resolves them.
  * **Collision** with the ground: die, stick (snow settles) or bounce.
  * **Lights:** an emitter light, and point lights on its brightest particles.
* **Volumetric fire:** a **Fire** emitter's flames are also a volume the path tracer marches through. The volume is shaped as a turbulent teardrop with tongues licking up, flickers, and leans in the wind. Its emission is integrated along each ray (`FlameAt` in `Shaders/volumes.slang`), so flames are seen through and light the scene. Sprites from a flame flipbook lick over it.
* **Scripts:** `Entity.Particles` plays an entity's effect. It has `Restart()`, `Burst(n)`, `Paused`, `Enabled`, `Speed`, `Alive`, `Set(setting, value)`, `GetFloat(setting)`, `GetVector(setting)` and `Use("Explosion")` (another effect's settings). `Effects.Spawn("Fireworks", position)` places an effect, and `Effects.List()` names them.
* **MCP:**
  * **Effects:** `list_particle_effects`, `spawn_particle_effect`, `create_particle_effect` (emitters from settings or a built-in base) and `save_particle_effect`.
  * **Emitters:** `get_particles`, `set_particles` (unknown settings are refused), `particle_control` (pause, play, restart, burst, speed, enable, disable) and `open_particle_editor`.

### Glass

A material with `transmission` > 0 is glass, tinted by its base colour. It comes in two kinds (`Graphics/Vulkan/Material.h`):

| Kind | Set by | Behaviour |
| --- | --- | --- |
| Thin walled (window panes) | `ior = 0` (default) | Light passes straight through |
| Solid | `ior > 0`, e.g. 1.5 | Light refracts into and out of the solid and is absorbed inside |

```cpp
Fox::Graphics::Vulkan::Material glass;
glass.roughness = 0.0f;        // > 0: frosted glass
glass.transmission = 1.0f;
glass.ior = 1.5f;              // Water 1.33, diamond 2.42
const float color[3] = { 0.80f, 0.94f, 0.90f };
glass.SetAttenuation(color, 2.0f); // The colour light keeps after 2 m inside the glass
AddSphere(center, radius, glass);
```

glTF models get solid glass from `KHR_materials_volume` (a `thicknessFactor` above 0) together with
`KHR_materials_transmission`. Solids must be closed meshes whose normals point outwards.

Limitations: light is not focused through glass (no caustics). The sun's light passes through solid glass straight,
tinted and absorbed, so a glass ball casts a light, coloured shadow rather than a bright focal spot. SVGF denoises the
glass surface itself rather than the view through it (the view through a curved solid changes too much with the
sub-pixel jitter for its history), so solids look softer with SVGF than with DLSS.

### Skinning and the tree in the wind

`RayTracingScene::AddSkinnedMesh` adds a mesh whose vertices follow joints: each vertex has up to four joints and
weights, and `SetJointMatrices` gives each joint's `pose * inverse(bind)` matrix. Every frame a compute shader
(`Shaders/skinning.slang`) places the vertices, the mesh's acceleration structure is refitted and the top level one
rebuilt. The shader also keeps where each vertex was in the previous frame, so the motion vectors follow the
deformation and the denoisers do not smear moving branches.

* **Still meshes cost nothing:** a mesh whose joints, morph weights and leaf growth have not changed is skinned once more
  (its previous positions catch up), then neither skinned nor refitted until it moves again. A paused game or a model
  with no animation playing drops out of the "skin" timing.
* **Packed bind pose:** each vertex's bind pose is 64 bytes, not 112: octahedral normal and tangent, 16-bit joints and
  weights. The skinning reads every one each frame, so this is less memory and less traffic.
* **Sparse morph targets:** each moved vertex lists only the targets that move it, in half floats (16 bytes each), instead of
  every target's offset for every vertex any target moves. For the 2.5 million vertex fox with 13 shape keys this is about
  20 MB instead of about 370 MB.
* **Timing:** before the skinning, the GPU waits for the previous frame's tracing where frames overlap. That wait is timed
  apart (idle, "previous frame") and no longer counted as skinning.
* **On an 8 GB GPU:** when the scene and other programs (Blender with a big model open, for example) fill the video memory,
  the driver moves buffers to system memory, and the skinning, which reads and writes every vertex each frame, can slow
  down tenfold or more. Close other GPU-heavy programs if "skin" jumps far above a few milliseconds.

The tree (`Graphics/Geometry/TreeGenerator`) grows as chains of tapered cylinders batched into one mesh: the trunk,
branches out of it, and smaller branches out of those. Each cylinder gets a bone as it is built, parented to the
previous cylinder (or, for a branch's first cylinder, to the one it grows from). The ring where two cylinders meet is
weighted half and half to both bones, so the wood bends smoothly at the joints.

Wind (`Animation/WindSkeleton`) treats every joint as an angular spring:
`I * angular acceleration = wind torque - k * angle - c * angular velocity`.

* Wind torque: drag on every branch segment from the wind's flutter (across the wind, up and down, a little along
  it), linearised about the gusty wind speed, summed over everything the joint carries, about the joint.
* Inertia: of that subtree about the joint. The stiffness `k` follows from a natural frequency that rises from
  0.45 Hz for the trunk to a few Hz for twigs. Damping is a fraction of critical.
* Gusts: roll across the scene with the wind.

**One wind.** The direction is the scene's (Environment window > **Wind towards**, saved with the scene), the same for
every tree. Instances of a tree share one rig but each has its own rotation, so a downwind bend computed in the mesh
would point every rotated instance a different way. So the rig only flutters, with no direction of its own. The steady
push downwind is each instance's **lean** (`WindSkeleton::UpdateLean`): a damped spring at the trunk's frequency that
tilts the whole instance about its base towards the wind, about 4 degrees at 8 m/s and more in gusts. It costs nothing
on the GPU: only the instance's transform in the top level structure changes. Speed, gusts, response and damping stay
per tree (Trees window > Wind).

Settings such as wind speed, gust strength, damping and response are in `WindSkeleton::Settings`; tree shape in
`TreeSettings`.

**Growing.** A tree can grow from a sprout (`Animation::TreeGrowth`, Trees window > Growth). It grows through the same
rig the wind moves:

* **Branches:** a growth front moves out from the root along the bones at a constant speed. Each bone scales up from
  its base as the front passes it, lengthening and thickening, and carries its subtree with it. So the trunk rises,
  and branches sprout where the front has been and reach out.
* **Size:** meanwhile the whole tree enlarges from **Sprout size** to its full size.
* **Leaves:** each leaf card unfolds from its stem, scaled about it in the skinning shader, when a second front
  reaches it. That front follows the branches by **Leaves follow by** (a fraction of the tree). The generator stores
  each leaf vertex's stem and its distance along the tree (`SkinnedMesh::growth`).

The geometry is generated once: growing costs no more than the wind. The wind keeps blowing while it grows.
**Duration** is from sprout to fully grown. **Loop** starts again once grown, the **Grown** slider scrubs (and
pauses), and **Play** / **Restart** run it. Play mode (`F5`) grows every growing tree from the start. Instances of a
tree grow together, and the growth settings are saved with the tree.

The bark uses every texture in `Textures/bark`:

| Texture | Use |
| --- | --- |
| `albedo.png` | Base colour (sRGB) |
| `normal.png` | Normal map, OpenGL convention: the tree's tangents are set up so its green channel points along the branch |
| `roughness.png`, `metallic.png`, `ao.png` | Packed when loading into one texture the glTF way: R occlusion, G roughness, B metallic |
| `displacement.png` | Pushes the trunk and branches out along their normals while the tree is generated |

The tree's thicker branches are subdivided to about 3 cm triangles for the displacement, about 80 000 triangles in
all. Their skin weights are kept, so the relief bends with the wind. Heights are averaged down to the triangle size
first, and the normal map adds the finer detail. Branches thinner than 2.5 cm stay smooth. The texture repeats every
meter along a branch, and a whole number of times around it, so there is no seam.

Ambient occlusion (`Material::occlusionTexture`, red channel) darkens light from the surroundings in crevices finer
than the geometry: sky light and light bouncing off other surfaces. Direct sunlight and lamps are not affected, as in
glTF. The tree is an object like the others: move it with the gizmos and the wind keeps blowing in world space.

### Tree editor

In edit mode (`E`) the **Trees** window lists the scene's trees.

* **Add tree** puts a new tree on the ground 12 m in front of the camera. **Duplicate** copies the selected tree's
  settings to a new one, and **Remove** deletes the tree.
* Clicking a tree in the scene selects it in the window. Clicking it in the list selects it for the gizmos.

| Section | What it changes |
| --- | --- |
| Placement | Name, position, turn, scale, stand on the ground (the gizmos do the same) |
| Trunk | Height, radius, taper, segments, ready-made **styles**; the **radius**, **surface**, **cross-section** and **curve** editors (below) |
| Branches | Levels, where branching starts, branches per segment, angle, length and thickness ratios, turn towards light |
| Randomness | Seed (and **New** for a random one), plus a separate amount for every random choice |
| Leaves | On/off, which branch level carries them, cards per segment, card size, droop, leaf relief |
| Fruit | On/off, clusters per twig, berries per cluster, berry radius and size variation, cluster radius, how low it hangs, fruit color and roughness |
| Bark relief | Displacement depth, texture size, triangle size for the relief, radius below which branches stay smooth |
| Materials | Bark and leaf textures of **this tree**, chosen from the images under `Textures/`, plus tint, roughness, alpha cutoff |
| Wind | Direction, speed, gusts, flutter, response, damping, sway frequencies, maximum bend (takes effect immediately) |
| Growth | Grows (from a sprout), how far grown (scrub), play / pause / restart, loop, duration, sprout size, how far the leaves lag |

**Style.** Ready-made trunks to start from: plain, old oak, baobab, twisted juniper, gnarled, palm and jungle buttresses.
Choosing one sets the radius, surface, twist and irregularity below, and nothing else. `Scenes/elegant_trees.json` shows
five trees shaped with them: a weeping cherry, a sculpted pine, a birch, a golden maple and a wisteria. A sixth, a rowan
(`Textures/Rowan`), carries red berry clusters among its autumn leaves.

**Radius over height.** A spline through the trunk's radius at evenly spaced heights (a factor on the tapered radius):
drag a point sideways. Presets: even, flared, bottle, waist and knobbly. Branches have one of their own (Branches >
Radius along each branch).

**Surface.** A spline surface over the unrolled trunk: control points on a grid **Around** it (u) and **Up** it (v), each
pulling the bark out or pushing it in. Drag a point up or down, or type its **Bulge**; light parts stand out. Presets:
smooth, ridges, rings, roots and random. *Surface on branches* passes some of it on to the branches. **Twist** winds
the shape and the bark around the trunk, and **Irregularity** adds random bulges and dents, different on every branch.
The geometry itself is shaped, so shadows and silhouettes follow it.

**Cross-section.** The trunk's rings follow a closed Catmull-Rom spline instead of a circle:

* **Editing:** drag its control points on the canvas. **Add point** inserts one after the selected point, and
  **Remove point** deletes the selected one.
* **Presets:** round, oval, ribbed and buttressed.
* **Blending:** *Shape at base* and *Shape at top* blend between the spline and a circle along the trunk, so a
  buttressed base can round out higher up. *Shape on branches* passes some of the shape on to the branches.
* **Spacing:** vertices are spaced evenly along the outline, and the bark texture repeats a whole number of times
  around it, so there is no seam.

**Curve.** The trunk's centre line is an open spline through horizontal offsets at evenly spaced heights, base to
top:

* **Views:** a front view (x) and a side view (z). Drag a point sideways in either view.
* **Buttons:** **More points** and **Fewer points** resample the curve. **Straight**, **Lean** and **S-curve** are
  presets.
* **Trunk wander:** under Randomness, adds random bending on top of the curve.

**Fruit.** Clusters of berries (corymbs, as on a rowan) hang from the outer part of the outermost leafy twigs:

* **Shape:** a stalk runs down from the twig to the cluster, then one to every berry. The berries lie on a dome, the
  middle ones highest, spread evenly by a sunflower spiral.
* **Mesh:** the berries are a third part of the tree's mesh, with a plain glossy color of their own (Materials has no
  fruit textures); the stalks are bark. Each berry is a slightly flattened sphere of 36 triangles.
* **Movement:** a cluster is skinned to its twig's bone, so it sways with it, and it unfolds with the leaves while the
  tree grows.
* **Randomness:** fruit draws from its own random sequence, so turning it on or changing it leaves the branches and
  leaves as they were.

**Per-tree textures.** Each tree has its own six texture slots for bark and for leaves (colour, normal, roughness,
metallic, occlusion, displacement):

* **Conventions:** each surface has its own normal-map convention and displacement inversion setting.
* **Loading:** textures load when first chosen and are then shared by every tree that uses them
  (`Scene/TextureLibrary`), including the packed occlusion/roughness/metallic texture.
* **Leaf shape:** the leaf colour's alpha builds the opacity micromaps, and the leaf texture's proportions set the
  card shape.

**How changes are applied.** While a control is being dragged the change waits for its release, unless *Live
update* is on. Then the renderer waits for the GPU and regenerates the trees whose shape changed. With two trees a
rebuild takes about 70–80 ms. It then rebuilds the trees on the GPU only:

* **Static geometry stays:** the scene's buffers are created with room for about 2.5 million tree vertices and 12
  million indices (the bar at the top of the window shows how much is used), so the static geometry is never touched.
* **What is rebuilt:** the tree part of the buffers, the trees' skinning data, opacity micromaps and acceleration
  structures.
* **Micromaps:** classifications are kept between rebuilds, so only the first build classifies micro-triangles.

### Instanced trees and mesh painting

Entities can share one tree: they are **instances** of it. The tree's geometry is generated, stored, deformed by the
wind and given a bottom level acceleration structure once; each instance is one more top level instance with its own
transform, so a forest costs little more than its distinct trees. Instances sway together (the deformation is
shared) and change together: editing the tree in the **Trees** window changes all of them (the window says how many
there are). **Add Instance** in the Trees window and **Duplicate as Instance** (Edit menu or the Hierarchy's
right-click menu) make instances; **Duplicate** makes a tree of its own. Scene files list each tree once under
`"treeAssets"` and tree meshes refer to it by index, so instances stay instances when loaded.

The **Mesh Paint** window (Window menu; `M` turns the brush on) paints models and trees onto the ground, the terrain
or the ground plane:

| Input / setting | What it does |
| --- | --- |
| Left mouse | Paints: fills the brush up to the density |
| `Ctrl` + left mouse | Erases what was painted under the brush |
| `[` `]` | Brush radius (the mesh brush while it is on, otherwise the terrain brush) |
| **Density** | Meshes per 100 m² the brush fills an area with |
| **Min spacing** | No two painted meshes closer than this (0: from the density) |
| **Same tree apart** | Instances of the same tree variant keep this far apart. A spot nearer to one gets another variant; if every variant stands too near, a new one is grown (while there is room for its geometry), and if none can be, the spot stays empty |
| **Meshes** | What the brush paints: models (from the list, or dragged from the Content Browser) and trees (any tree of the scene, or a new one), each checked or not, with a weight (how often it is chosen), a scale range, random rotation and how far into the ground it goes. Models can tilt with the slope. Trees have **Variants**: the same tree grown from other seeds, each one geometry for all its instances |

Painted meshes land on the ground where they are painted: models with their lowest point on it, trees upright with
their base slightly in it. They go under **Painted** in the Hierarchy, one group per mesh (big groups start folded).
While a stroke lasts its new meshes show as dots; the scene rebuilds once when it ends. **Drop to Ground** (Edit menu,
or right-click in the Hierarchy) puts any entity back onto the ground.

Limits: every distinct tree takes room in the space reserved for dynamic geometry (`DYNAMIC_VERTEX_CAPACITY`, 2.5 M
vertices: about half a dozen detailed trees), so variants are few and instances many. Up to 16,384 top level instances:
half for models and spheres, the rest for trees.

### Cluster level of detail (trees)

On GPUs with `VK_NV_cluster_acceleration_structure` (NVIDIA RTX, recent drivers) trees are traced with continuous
level of detail, after Nanite, through cluster acceleration structures (RTX Mega Geometry). `FOX_NO_CLUSTER_LOD=1`
traces them at full detail as before, for comparisons; GPUs without the extension do that anyway.

When a tree is generated, its mesh is cut into clusters of up to 128 triangles (`Graphics/Geometry/ClusterLod`, with
[meshoptimizer](https://github.com/zeux/meshoptimizer), vendored in `ThirdParty/meshoptimizer`). Neighbouring
clusters are grouped and each group is simplified to about half its triangles with its border locked, then cut into
new clusters: the next level. Repeating that builds a graph from the full tree (about 2 200 clusters, 310 000
triangles) up to a single cluster, in about 0.2 s. Each group records the error its simplification made and a bounding
sphere. Leaf cards are not simplified that way (it would wreck their cutouts): their levels keep every other card and
enlarge the kept ones so the canopy covers as much.

Every frame (`Graphics/Vulkan/Raytracing/ClusterLodPass`, `Shaders/cluster_lod.slang`):

1. Each instance picks its clusters: those whose own error is under the threshold seen from the camera while their
   group's is not. Groups share their error and bounds and errors grow up the graph, so the picked clusters always
   cover the tree once, without cracks. The CPU narrows the candidates per instance to the levels its distance can use.
2. Every cluster some instance picked is instantiated from its template (built once, in the bind pose) with its
   vertices as the wind left them this frame. A cluster is built once however many instances use it.
3. Each instance gets a bottom level structure made of its clusters' structures (no triangles: fast), patched into
   its top level instance before the top level build.

Hit shading needs no changes: each cluster is a submesh, the instance's custom index its tree's first cluster and
the cluster ID the cluster. **Render > Tree Detail** sets the error allowed, in pixels of the displayed image (1 by
default; larger is coarser and faster). The window title shows how many clusters were built and traced, and the GPU
times break the scene update down (skin, lod select, clusters, instances, tlas).

Measured on an RTX 3070 Laptop with a painted forest of 238 trees (7 variants), same view, 1280x840:

| | Full detail | Cluster level of detail |
| --- | --- | --- |
| Skinning (+ refits) | 25 ms | 4 ms |
| Selection, cluster and instance structures | | 7 ms |
| Trace | 99 ms | 42 ms |
| GPU frame | 144 ms | 63 ms |

Limits: the cluster structures take memory: about 525 MiB for those 7 variants (templates, a structure for every
cluster there is, and instance structures for up to 524 288 clusters; past that budget every tree gets coarser for a
while). Clustered leaves are alpha tested by the any-hit shader, without opacity micromaps. The level of detail is
chosen for the camera: reflections and shadows see the same clusters.

### Water

**Create > Water** makes an entity with a Water component: a rectangle of water centred where the entity is, filled
up to its height and then left to flow. It lies on the ground (the terrain or the ground plane, sampled when it is
placed): it fills hollows, runs down slopes and leaves dry land dry, so the shore is wherever the water meets the
ground. On flat ground it stands as a sheet whose edges show; in a terrain basin it makes a lake.

**Motion** (`Scene/WaterSimulation`, `Shaders/water.slang`): the shallow water equations, the Navier-Stokes equations
averaged over the depth, on a staggered grid on the GPU. Waves the wind raises are added to it (below). Each step the velocity is carried along by itself
(semi-Lagrangian advection), spread by viscosity, pushed down the slope of the surface by gravity (the pressure
term), slowed by bed friction and driven by the wind's stress; then each cell's depth changes by what flows in and
out, with each cell's outflow limited to what it holds. Steps are small enough for waves (sqrt(g h)) to cross at most
a third of a cell, so a frame takes a few. The grid's edges are walls. Rain drops, the wind's gusts and clicks in edit
mode (with **Splash where clicked** on) add dips with a ring around them, which the water carries away as waves. The
volume is read back every second and what rounding took is put back, so the water level holds.

**Waves** (`WaterSwell` in `Shaders/water_waves.slang`): shallow water equations move every wave at one speed and make
no wind waves themselves, so a sum of them is added to the mesh: from a little over a metre (what the cells can show)
to several metres with more wind (at most a fifth of the water's size), around the wind's direction, each at its own
speed (omega^2 = g k). They grow steeper with the wind, flatten in the shallows, ride on the current, and floating
bodies bob on them. **Gusts** (cat's paws) are ruffled patches running over the water with the wind, which show its
movement from afar.

**Current** (a river): with **Flows** on, the water is held **Rise** above its level around the **Inflow** and **Drop**
below it around the **Outflow** (points in the riverbed, metres from the water's centre). The fall between them drives
a real current along the bed, as fast as the slope and the bed's friction allow, round every bend. Water then comes
and goes, so the volume is not held. The shading shows the current: ripples 20 cm to 3 m long, and thin streaks of
bubbles drawn out along the flow (seen from afar), the more the faster it runs, both carried downstream. They are moved along the flow
in two phases half a cycle apart, each fading out before it would stretch (a flow map). They show the motion from
afar, where the wind's ripples are too fine to.

**Look**: water is a dielectric with an index of refraction of 1.333. The path tracer reflects and refracts it by
Fresnel and absorbs light along each path through it (**Colour in depth** after **Clarity** metres: shallow water
looks clear, deep water blue-green), and the sun lights the bed through it. The wind's ripples finer than the
simulation's cells (1.5 cm to 1 m, `Shaders/water_waves.slang`) are added to the shading normal: waves spread
around the wind, each travelling at its own speed (omega^2 = g k + (sigma / rho) k^3: capillary and gravity waves),
the short ones rising in a light breeze and the long ones with more wind. Waves too fine to show at the distance turn
into roughness instead of flickering (a third of it: all would blur what the water reflects). The sun and lamps glint
on it. Where the camera sees water, each pixel's path follows either its reflection or what is seen through it, picked
at random and weighted. **Render > High Quality Water** (off by default; `"highQualityWater"` in
`Settings/Render.json`) follows both, and adds the fine ripples in every ray: crisper waves, and a slower frame the more
of the view is water (28 -> 33 ms by the lake in my_yard, Balanced at 1920x1060 on an RTX 3070 Laptop). The denoiser
(DLSS) is told of the surface with the bed's colour, not of the bed as with other glass: the bed stands still, and the
waves would be averaged away. The surface keeps where it was a frame ago, for motion vectors.

| Setting | What it does |
| --- | --- |
| Size, Cell size | Extent and resolution (at most 512 cells a side); changing them places the water anew |
| Colour in depth, Clarity | Absorption: the colour white light keeps after that many metres |
| Roughness, Ripples | Micro roughness of the surface; strength of the fine wind ripples |
| Waves | Strength of the waves a metre long and longer (0: none) |
| Wind, Wind towards, Gusts | The wind: its stress drives the flow, its gusts ruffle the surface, its ripples shade it |
| Rain, Drop size, Drop strength | Raindrops per square metre and second |
| Viscosity, Bed friction | How quickly motion smooths out, and how much the bed slows it (shallow water more) |
| Flows, Inflow, Outflow, Rise, Drop, End radius | A current from the inflow to the outflow, driven by the fall between them |
| Foam, Foam lifetime | How much foam breaking water makes; seconds for it to fade to a third |
| Spray, Droplet size, Droplets in flight | How many droplets are thrown up, their radius, and room for them at once (0: none) |
| Always update | Off: water out of sight is updated less (below) |

**Out of sight** water costs less: when no wet part of it is in the camera's view and none is within 12 m, it moves in
every fourth frame only (and slower), and over 60 m away, or taken out by the culling grid, it is paused, with its
acceleration structure left as it is. It goes on in the very frame the camera turns to it. Water something floats in
always moves, and so does water just placed (10 s, a river 30 s), so it has settled when it is first seen. It saves
0.2 ms (alpine_valley) to 0.6 ms (enchanted_forest) of GPU time a frame on an RTX 3070 Laptop.
**Always update** turns this off for one water, for example one a distant mirror shows.

**Foam** is a field on the grid, made where the water breaks or churns: steep wave faces (about to break), converging
flow (wave fronts, bores), water running against the shore, fast turbulent water, drops and splashes, and spray falling
back. The current carries it (semi-Lagrangian) and it fades as its bubbles burst. Each surface vertex takes its amount;
the closest hit shader turns it into coverage, patchy streaks over noise drifting with the wind (a little foam is a few
specks, a lot a sheet), and where it covers the water is white, rough and opaque: a froth scatters light every way.

**Spray** is droplets thrown up where foam is made, faster where the water breaks harder, and torn off the crests by
wind above 9 m/s (spume). They fly under gravity and quadratic air drag towards the wind (the small ones drift
furthest) and land back as foam. Each droplet is a small octahedron in a second surface whose acceleration structure is
built anew every frame; droplets not in flight have NaN corners, which the build skips. Spray is white: many droplets
smaller than a pixel scatter light between them (and clear glass that small would trap rays by total internal
reflection until they ran out of bounces, and look black).

Moving the entity places the water anew once it stops (the simulation starts over). `FOX_WATER_DEBUG=1` logs the
depth range, volume and steps every second.

Limits: a vertical wave front cannot break (the equations have one height per point: breaking shows as foam and spray
instead), spray does not collide with objects, and light refracted through the surface is not focused into caustics on
the bed.

### Sky

Each scene has its own environment map: the equirectangular HDR image around it that lights it from every direction.
Pick it in the **Environment** window under **Sky** (every `.hdr` file under `Textures` is listed) and set its brightness
there (keys `9` and `0` change it too). Both are saved with the scene (`environment.environmentMap` and
`environment.environmentIntensity`) and switch when another scene opens. `Textures/environment_map.hdr` is the default;
`Textures/sky/enchanted_twilight.hdr` is a violet twilight with stars, a moon and a gold glow on the horizon.

`Scenes/enchanted_forest.json` uses it: a valley of blossoming trees, a glowing river with stone bridges and
waterfalls, crystals, lanterns along the paths and a portal shrine on a cliff, lit by moonlight, fireflies and the portal.

**The living portal:** the portal's vortex is alive (in the editor too). Its violet swirl spins into the centre while
five cyan spiral ribbons in front of it turn the other way, and twelve crystals circle the rim. All the while it
shape-shifts: it sinks into a deep funnel and bulges back out, rings ripple inwards over it, its rim pulls into a turning
five-pointed star, its middle winds tighter and looser, and every few seconds the crystals are flung outwards and drawn
back. It is the "Portal swirl" entity under "Portal": a rigged model (`Models/EnchantedForest/portal_vortex.glb`) whose
looping Animator clip (`Animations/Portal/VortexSpin.foxanim`) turns its three layers, and whose Morph component's waves
play its shape keys (Funnel, RippleA/B, StarA/B, Twist, Flare: change their periods and ranges in the Inspector).
`Tools/make_portal_vortex.py` builds it (plain Python, run from `FoxVulkanPathTracer/`): it writes the vortex and its
clip from the portal's own swirl texture and takes the old flat swirl out of `portal.glb`.

**The spell duel:** press **O** while playing (when no other cutscene plays; skip the intro with Space first) for the
"Spell duel" cutscene on the portal plaza. Repyh and Fake Repyh, two HyperFoxes, glare at each other (Angry). Repyh yells
"You faker, I am the real Hyperfox." and Fake Repyh yells back "No, I am you idiot." (Yelling, subtitled, over the
other's shoulder). Then Repyh says "I kill you!" and casts (CastingSpell). Magic gathers in his hand, a beam of violet
sparks shoots at Fake Repyh's chest and bursts there, and Fake Repyh falls dead (Dying). The cutscene (Window >
Cutscenes) holds the camera, the clips and the subtitles. `Scripts/SpellDuel.cs` on the "Spell duel" entity plays it on O
and makes the spell's particles on the cutscene's Charge and Cast script events (colours, timing and effects are its
fields).

### Time of day

**Environment window > Time of day** (saved with the scene; `Scene/Raytracing/MainRayTracingSceneTimeOfDay.cpp`) lights
the scene by the hour:

* **The sun** is the "Sun" entity's directional light (else the first directional light). The hour, the **Latitude**
  and the **Day of the year** place it as the real sun: it rises in the east, climbs to its noon height and sets in the
  west, higher and for longer in summer. **North** turns the compass (0: north is -z, the sun rises at +x). The lower it
  is, the more air its light passes through, which takes out blue first: white at noon, golden in the evening, red at
  the horizon.
* **The moon** lights the night once dusk deepens: faint and blue, from opposite the sun, with soft shadows.
* **The sky** (the environment map, through its brightness and a tint) is full by day, warm around sunrise and sunset,
  and fades through civil and nautical twilight to the **Night sky** brightness (3% by default) in the **Night sky
  colour**. Fog and clouds are lit by it and the sun, so they darken too.
* **Night exposure** brightens the image at night by that many stops (1.5 by default), so the game stays playable while
  still clearly darker. Set it to 0 for a truly dark night.
* **Hour** has a clock slider and buttons for dawn, morning, noon, evening, dusk and night. **Day length** is the
  seconds of game time a whole day takes (20 minutes by default; 0 keeps the hour). Time passes while the game plays,
  stops when it is paused, and goes back to the scene's hour when play stops. **Time passes in edit mode** lets it run
  in the editor too.
* While it is on, the sun's direction, colour and intensity are the time of day's (its own **Sun intensity** and
  **Sun colour** give the light high in the sky). Turning it off puts the sun back as it was.

**Scripts:** `Sky.TimeOfDay = true`, `Sky.Hour = 21.5f`, `Sky.DayLength = 600f`; read `Sky.IsNight`, `Sky.Daylight`
(0 at night to 1 by day), `Sky.SunElevation` and `Sky.SunAzimuth`, for example to turn street lamps on at dusk.

**MCP:** `time_of_day {enabled, hour, day_length, run_in_editor}` sets what is given and answers with the hour, the
sun's elevation and azimuth, the daylight and the phase (day, low sun, twilight, night). The other settings are
`timeOfDay` in `set_environment`.

### Volumetrics: fog, clouds and smoke

The path tracer scatters light in participating media (`Shaders/volumes.slang`). They are lit by the sun, the lamps
and the sky, shade what is behind them, and cast shadows:

* **Fog** (Environment window, or **Create > Effects > Fog**): height fog, thickest at its **Base height** and
  thinning exponentially above it (**Height falloff**). Its optical depth along a ray has a closed form, so where a
  ray meets it is sampled exactly, and fog costs no marching.
* **Clouds** (Environment window, or **Create > Effects > Clouds**): a layer of the sky between **Bottom** and
  **Top**, shaped by noise that drifts with the **Wind**. **Coverage** sets how much of the sky they fill. They shade
  the ground (**Cast shadows**).
* **Smoke** (**Create > Effects > Smoke** and **Glowing Smoke**, or a **Volume** component on any entity): a puff (or
  box) of **Size** metres, turned and scaled with its entity. Noise eats ragged edges, wisps and gaps into it, and
  drifts through it (**Drift**: rising smoke). It can glow (**Glow**: fire, embers), lighting what is around it
  through the paths that meet it. At most 8 render at a time; the selected one shows its box.

How it works:

* **Finding the media:** on every path segment the media are sampled for where the ray first meets them, each on its
  own, and the nearest wins. Fog is sampled analytically. Clouds and smoke are marched in a fixed number of jittered
  steps (fewer on later bounces and for shadow rays). Empty sky is skipped after the clouds' first noise octave.
* **Scattering:** where a path meets a medium it scatters (Henyey-Greenstein, forward scattering set per medium).
  Light is sampled there as at a surface, with the phase function in place of a BSDF and shadow rays that pass
  through the media. Colour is the single scattering albedo: white scatters, dark absorbs.
* **Multiple scattering in clouds:** paths stop after a few volume bounces, which would leave the inside of thick
  clouds black. So light reaching a point in a cloud sums octaves of weaker extinction and wider scattering (as in
  Wrenninge et al., "Oz: the great and volumetric").
* **Fog bounces:** fog scatters on once; after that only its direct light is gathered.
* **Denoising:** clouds, smoke and dense fog seen against the sky are described to the denoiser as a surface where
  they begin, with their opacity along the ray as its albedo. The light in them is smoothed, and their edges and
  wisps stay sharp.

Media are grey (the same extinction for every colour), and smoke volumes do not act as light sources for light
sampling (glow is found only by the paths). The cost depends on how much of the view they fill. Measured at 1280 x 840
on a laptop RTX 3070 (the trace pass, before the GPU heated up and throttled): 7 ms without media, about 15 ms with
fog everywhere, 20 to 26 ms with clouds.

### Audio

Sound and music play with [miniaudio](https://miniaud.io) (v0.11.22, public domain / MIT-0, vendored in
`ThirdParty/miniaudio`). Files are mp3, wav or flac, kept in `Sounds/`. Short files are decoded once and kept, long
ones (above 1 MB) are streamed. There are two buses under the master volume, **music** and **effects**, with their
volumes in the Environment window's **Audio** section. The camera is the listener.

**Sound component** (Inspector > Add Component > Sound, or **Create > Audio > Sound** / **Background Music**):

* It plays a file while the game plays: **Play when the game starts**, or when a script asks.
* **In the world (3D)**, it is heard from where its entity is and follows it, at full volume within **Full volume
  within** metres and quieter until **Fades out to**.
* **Background music** makes it the game's music instead: one track at a time, the same everywhere, and a new one
  crossfades.
* **Loop** repeats it; otherwise it plays once.
* **Volume** and **Pitch** set how loud and how high it plays.
* **Preview** plays it in edit mode too.

**Scripts** play sounds on events:

```csharp
public override void OnTriggerEnter(Entity other)
{
    hit = Audio.PlayAt("Sounds/damn_mad_fox.mp3", Entity.Position, volume: 1.0f, pitch: 1.25f); // From here
}
public override void OnTriggerExit(Entity other) => hit.Stop(0.5f);   // Fades out over half a second

Audio.PlayMusic("Sounds/damn_mad_fox.mp3", loop: true, volume: 0.5f, fadeSeconds: 1.5f);   // Background music
Audio.PlayMusic("Sounds/damn_mad_fox.mp3", loop: false);                                  // Once
Audio.StopMusic(fadeSeconds: 1.0f);
Entity.Sound.Play();                                                  // Its Sound component
```

| | |
| --- | --- |
| `Audio` | `Play(file, volume, pitch, loop)` (the same everywhere), `PlayAt(file, position, volume, pitch, loop, minDistance, maxDistance)`, `PlayMusic(file, loop, volume, fadeSeconds)`, `StopMusic(fadeSeconds)`, `MasterVolume`, `MusicVolume`, `EffectsVolume` |
| `Sound` (what they return) | `IsPlaying`, `Stop(fadeSeconds)`, `Volume`, `Pitch`, `Position` |
| `Entity.Sound` | Its Sound component: `Play()`, `Stop()`, `IsPlaying`, `File`, `Volume`, `Pitch`, `Loop` |

Pausing the game (`F6`) pauses its sound, and stopping play stops it all. In `Scenes/scripting-demo.json`:

* `MusicPlayer` plays background music, looping (its **loop** field off: once). The Interact action (F) stops it and
  starts it again.
* `GoalZone` plays a sound from the zone while the player is in it.

Without an audio device the engine says so on the console and runs silent. `Audio/AudioEngine` keeps miniaudio, and
the `windows.h` it brings, to itself.

### Prefabs

A prefab is an entity and everything under it saved as a file (`Prefabs/<Name>.prefab.json`), placed in scenes any
number of times. Each placement (an instance) can differ from the prefab: its **overrides**.

* **Make one:** right-click an entity in the Hierarchy > **Create Prefab** (or **Edit > Prefab > Create Prefab**). The
  entity becomes its first instance.
* **Place one:** **Create > Prefab > <name>**, in front of the camera. Instances show blue in the Hierarchy, their
  prefab's name after them; what is under an instance is a paler blue.
* **Override:** just edit an instance (or anything under it) in the Inspector. Whatever differs from the prefab is an
  override of that instance only: a component's field (a sphere's radius, a material, a light's colour), whether
  an entity is active, a component added or removed. The instance's **Prefab** section lists its overrides, each
  with **revert**.
* **Apply to prefab:** the instance as it is becomes the prefab. Every other instance updates, and keeps its own
  overrides: change the prefab's material and the instance with a bigger radius gets the new material at its
  bigger radius.
* **Revert all** takes the instance back to the prefab. **Unpack** unlinks it: what is under it stays, as ordinary
  entities.

An instance's transform and name are always its own. Overrides are found by comparing the instance with its prefab
field by field (`MainRayTracingScene::GetPrefabOverrides`), so no edit has to be recorded as one. A field that holds
a whole object (a material) is one override. Entities are matched by their path of names under the instance
(`Wheel/Hub`). Things added under an instance are not kept by it, so add them to the prefab (edit an instance,
then Apply).

Scenes save an instance as its prefab file, its transform and its overrides:

```json
"components": {
  "transform": { ... },
  "prefab": { "file": "Prefabs/Glass_ball.prefab.json", "overrides": { "|mesh|radius": 0.6 } }
}
```

When the scene loads, every instance is made from its prefab with its overrides on top. Prefabs can contain
instances of other prefabs (8 deep at most). A prefab file is read again when it changes on disk. Its trees are
shared by all its instances: one geometry, like tree instances.

### Play mode

**Play** (`F5`, the toolbar above the view, or the **Play** menu) runs the game on a copy of the scene. **Stop** puts
the scene back exactly as it was when play started, whatever the game or you did meanwhile.

**Game time** drives everything that moves while it plays: physics, agents, growing trees, water, wind, and the drift
of clouds and smoke.

* **Pause** (`F6`) freezes it.
* **Step** (`F7`) advances one frame of 1/60 s, paused.
* **Speed** (the toolbar's slider, or **Play > Speed**) runs it from a standstill to 16 times as fast.
* A long frame (a hitch, a breakpoint) counts as at most 0.1 s, so nothing tunnels or explodes after it.

The toolbar shows the game time and frame.

**Systems run in a fixed order** every frame (`MainRayTracingScene::Update`):

1. Transforms
2. Agents
3. Physics (fixed 1/60 s steps)
4. The renderer's copy of meshes, lights and water
5. Animation (water simulation, wind, growth)

Entities given a Physics component while it plays (created by hand, or by the game later) join the simulation at once.

**Smooth motion.** Physics steps at a fixed 1/60 s while frames come at their own rate (30 or 40 fps on the laptop
presets), so a frame holds one or two steps, or none. Each frame draws a dynamic body between its last two steps'
states, by how far time is into the next step: drawn where the last step left it, a rolling ball moved unevenly (its
speed on screen varied 34% from frame to frame at 40 fps; drawn in between, 5 to 7%).

**Glowing without a hitch.** A material whose emission a parameter drives (a script fading an object's glow in and
out: `Material.SetScalar`) has its triangles in the light list from the start, dark and never picked, up to 8,192 a mesh.
It starts and stops glowing at once, and lights its surroundings as it does. Before, each start and each stop rebuilt the
scene. Larger meshes still do.

**Spawning without a hitch.** A model a script spawns while the game plays (`Scene.Spawn("box", ...)`) is added to
the ray traced scene at once when the scene already has its mesh: one more top level instance sharing its geometry and
structures, and its lights (the light buffer keeps room for 1,024 more). Before, every spawn rebuilt the scene (a 0.3 to
0.6 s freeze in the scripting demo for each box dropped). A model the scene does not have yet still rebuilds it once.
Destroying while playing only hides; stopping play puts the scene back as it was. Particle effects work the same way
(`Effects.Spawn` takes one of the spare particle surfaces each rebuild reserves; see Particles).

**Game camera.** An entity with a **Camera** component (**Create > Game Camera** makes one where the view is, looking
the same way) is what the game looks through while it plays. It looks along its -Z axis, with its own field of view;
of several, the enabled one with the highest **Priority** wins.

* **Free camera** (`F8`, **Play > Free Camera**, or the toolbar's camera button) lets go of it, to fly around the
  running game with `W A S D R F` and the mouse, and `F8` takes it again. It starts where the game's camera was. While
  it flies, the keyboard and mouse are the camera's: the game's scripts get none of them, so the player stays put. The
  game itself keeps running, and a label on the screen says the camera is free.
* Stopping returns the editor's view to where it was before play.
* The selected camera shows where it looks.

**The copy.** When play starts, the scene is saved in memory (the same JSON as a scene file) along with every
component's values. When it stops:

* **Quick restore:** if the same entities are there with the same kinds of components, every value goes back in
  place: transforms, names, physics, agents, lights, water settings, smoke, cameras, whether meshes show. Instant.
* **Full restore:** otherwise (entities created or deleted, meshes changed, anything that rebuilt the scene), the
  whole scene is restored from the saved copy, with one rebuild (about a second). Its trees are the same trees, so
  they are not generated again.

Saving while it plays saves the scene as it was when play started; loading a scene stops play without restoring.

### Projects

A game can live in a folder of its own, a **project**, which can be a git repository of its own: its scenes, models,
textures, materials, effects, prefabs, sounds, animations, fonts, scripts and settings, and nothing of the engine
(`Core/Project.cpp`).

* **Two roots.** The engine's folder holds its compiled shaders and its built-in assets (the sky, particle sprites,
  the default tree and terrain textures, fonts, the demo models). The project's folder is the working directory, so
  every path in scenes and settings is relative to it, and everything the editor writes goes there (scenes, prefabs,
  materials, scripts, settings, `Editor.log`). A file is opened from the project if it has one of that path, else from
  the engine's folder: a project uses the built-in assets without copying them, and overrides one by having its own
  file of the same path (a sprite, a setting, even a shader).
* **The lists** (Content Browser, model, texture, sound, font, animation, prefab, material and effect pickers, MCP's
  `list_files`) show the project's files and the engine's together. In the Content Browser the engine's are marked
  `engine`; right-click > **Copy into Project** makes one the project's own, to change it or to keep the project whole.
* **File > New Project...** makes one in a folder (made if needed): `FoxProject.json` (its name), the asset folders, a
  `.gitignore` (the editor's log, the MCP settings, start scenes being published, script build output, Blender
  backups), `Scripts/Scripts.csproj` for IntelliSense in an IDE and `Open in Fox Engine.foxproject`. It starts empty: ground and sun, until a scene is
  saved as `Scenes/default.json`.
* **File > Open Project...** (a folder, or one of the recent ones) and **File > Open Recent** open another: the editor
  starts again on it, so save the scene first. The window's title names the project.
* **Starting on one:**
  * **Just start `FoxEngine.exe`:** it opens the project that was open last (the engine's samples if that folder is
    gone; File > Open Recent > Fox Engine (samples) goes back to them).
  * **Double-click** a project's `Open in Fox Engine.foxproject`, or right-click its `FoxProject.json` > **Open in Fox
    Engine** (Windows 11: under Show more options). The editor registers these for the current user (no administrator)
    each time it starts from a new place, so the newest editor started is the one they open. `.json` files keep
    opening in their own program.
  * Drop the project's folder or its `FoxProject.json` onto `FoxEngine.exe`, or `FoxEngine.exe --project <folder>`, or
    start the editor in the project's folder.

  The engine's folder is found by its compiled shaders: the folder started in, the executable's folder (installed), or
  the source folder from the build output (`x64/Release`).
* **Migrating:** `FoxProject.json` says which engine version the project is of (`engineVersion`). Opening a project of an
  older one brings it to the engine's version, however it is opened; the status bar and `Editor.log` say so. Files this
  changes are kept as they were in the project's `.foxbackup/` (ignored by git). Scenes of older versions load as they
  are and are written in the latest format when saved. A project of a newer engine opens with a warning, unchanged, and
  a scene in a newer format does not open. The steps are in `Core/Project.cpp` (`MIGRATIONS`), and the engine's version
  in `Core/Version.h`: the patch number goes up with a bug fix, the minor one with a feature.
* **Publishing** a project's scene takes the engine's shaders and whichever built-in assets the game uses, with the
  project's own files (**Only the assets the game uses** off: all of the project's files, and the built-in ones it
  uses).
* **From MCP:** `create_project {folder, name, open}` makes one (and with `open` starts the editor on it: the
  connection ends). `get_scene_info` gives `project_folder` and `engine_folder`.

### Publishing a game

**File > Publish Game...** makes the project into a game that runs without the editor, starting with a scene of your choice
(`Editor/GamePublisher.cpp`):

* **Name** names the game's window and its executable (`My Game.exe`).
* **Folder** is where it goes, outside the project (default `../Published/<name>`, ignored by git). A game published
  there before is replaced; a folder with other files in it is refused.
* **Version** is shown on its splash screen and goes into its installer.
* **Start scene** is the scene the game starts with: the one open in the editor (the default), or one of the project's
  scenes, which is remembered in its `FoxProject.json` (`startScene`). The open scene goes in as it is now, another
  one as it was last saved. In the engine's own folder the choice lasts until the editor is closed.
* **Fullscreen** and **Render preset** are how it starts; it keeps the editor's render pipeline.
* **Splash image** is shown while the game loads, in place of the Fox Engine logo, with the game's name (as the
  window's title) and version: a PNG, JPG, BMP or TGA of any size and shape (the splash window takes its proportions).
  One from the project goes in with the assets; one from elsewhere (a full path) is copied into the game's `Splash/`.
* **Icon** becomes the game's own: it is written into the published executable's icon resources, so Explorer, the
  taskbar, the game's window and splash, shortcuts, Windows' installed apps and the installer all show it. An `.ico`
  goes in as it is; an image (PNG...) is made into one in the sizes Windows uses (256 down to 16 pixels), padded to a
  square with transparency.
* **Only the assets the game uses** (on by default) copies just the files the level refers to, rather than every
  file of the asset folders. The start scene is read for the paths it holds (models, textures, terrain layers and
  heights, animations, sounds, prefabs, materials, particle effects, decals, cloth and tree textures), and so is every
  file those lead to in turn: prefabs, `.foxmat` materials, `.foxfx` effects, `.gltf` buffers and images. Scripts are
  read too, as a script may load a scene, prefab, material or effect by name, and the engine's own files (the sky,
  the splash logo, the default font, the particle sprites when there are particles) always go. The result lists the
  files left out, and any file the level names that does not exist. Turn it off to copy everything, for a game that
  loads assets by paths built at run time.
* **All the project's scenes:** the scenes the scripts (or a script's fields in the Inspector) name go in with their
  assets, for `Scene.Load`. Turn this on when their names are made at run time (`"level" + number`).
* **Make an installer** also makes `<name> Setup <version>.exe` beside the game's folder, with
  [Inno Setup 6](https://jrsoftware.org/isinfo.php) (`winget install JRSoftware.InnoSetup`; the option is greyed out,
  with **Look again**, until it is installed). **Version** and **Publisher** go into it, and the game's icon is the setup program's. It installs for the current
  user without asking for administrator rights (`%LOCALAPPDATA%\Programs\<name>`), adds Start menu and optional
  desktop shortcuts and an uninstaller, offers to start the game when done, and, for a game with scripts, warns when
  the .NET runtime is missing. Each game gets an install id from its name, so a new version installs over the old one.
* **Open Folder**, **Run Game** and **Show Installer** appear when it is done.

**What the folder holds:** the engine's executable and libraries (DLSS, SDL2 and the Visual C++ runtime, so it needs
nothing installed but the GPU driver and, for scripts, .NET), the C# host (`Scripting/`), the assets (models without
their `.blend` sources), scripts as `.cs`, compiled shaders, settings, the start scene (`Scenes/Start/<name>.json` for the
open one, with its terrain files) and `Game.json`. The copying runs on a thread of its own with a progress bar. `my_yard` makes
a 70-asset-file game (286 MB) with 36 files left out, and a 289 MB installer.

**From MCP:** `publish_game {name, folder, start_scene, fullscreen, only_used_assets, all_scenes, installer, version, publisher, splash, icon}`
publishes the same way (`start_scene` `""`: the open scene; left out: the one chosen in the window) and answers when done, with the asset counts, the files left out, missing files and the
installer's path.

**Running as a game** (`Platform/GameConfig.cpp`): `Game.json` beside the executable makes the engine start as that
game, from its own folder whatever folder it was started from. The splash screen shows while it loads, then it plays
the start scene at once, through its game camera. There is no editor: no edit mode, menus or renderer keys; the
keyboard and mouse are the game's scripts', Escape quits (unless a script is using the key: a menu it opens or shuts) and T switches fullscreen. The window has the game's name,
there is no console window, and what the engine prints goes to `Game.log` in the game's folder. (The editor has no console window
 of its own either: one Windows opens for it, started from Explorer or Visual Studio, is closed at once. Started from a
 terminal it prints there too, and `FOX_CONSOLE=1` keeps its own console. It prints to `Editor.log` in the project's folder, the working directory, and to its **Window > Log**: every line
 with its time, errors in red and warnings in orange, a filter, **Clear**, **Copy** (the lines shown), **Auto-scroll**,
 and **Timings** to show the renderer's `[GPU]` lines, hidden by default.) Its scripts are compiled when it starts,
so the computer running it needs the .NET runtime, as the editor does, and an RTX GPU for the path tracer.

### Plugins: generating 3D models

**Window > Plugins** lists the parts of the editor that are off until you turn them on. Which are on is kept for you, for
all projects, in `%LOCALAPPDATA%/FoxEngine/Plugins.json`. Published games have none.

The **TRELLIS.2 Model Generator** makes a textured 3D model from a description, from images, or both. It can only be
enabled on an NVIDIA graphics card with at least **24 GB** of video memory; on others the window says what is missing. It
then opens from **Window > Generate 3D Model** or **Create > Generate 3D Model...**, and by MCP (`generate_model`).

* **First use:** the window's **Download** gets the models and libraries (about 25 GB) from GitHub and Hugging Face into
  `%LOCALAPPDATA%/FoxEngine/Plugins/Trellis2`, checks them, and goes on from where it was if it is stopped.
* **Describe the model:** TRELLIS.2 itself only takes images, so the front is first drawn from the text (FLUX.2 klein 4B).
* **Front, Side, Back:** images of the model (PNG, JPG, BMP or TGA; backgrounds are cut out). Only the front is needed, or
  the text instead of it. For the side, say at which side of the image the model's front is.
* **Redraw the images to match the description:** with both, the images are changed to what the text says first. Turn it
  off to use the images as they are.
* **Quality:** Fast (a 512 grid, about 2 minutes on an RTX 5090), Standard (1024, about 5 minutes, up to 10 with three images) or High (1536).
  **Triangles** limits the model's, **Seed** makes another model of the same.

The model goes to the project's `Models/` folder, or the engine's when no separate project is open, as a new file, and
into the scene (unless turned off). The editor can be used meanwhile, and **Cancel** stops it.

The generator is C++ throughout, run as programs of their own so their video memory is freed afterwards:
`FoxTrellis.exe` ([trellis.cpp](https://github.com/pwilkin/trellis.cpp) in `ThirdParty/trellis`, built with the solution)
and `sd-cli.exe` ([stable-diffusion.cpp](https://github.com/leejet/stable-diffusion.cpp), downloaded). To see how the
editor is on a smaller card, set the environment variable `FOX_VIDEO_MEMORY_GB`.

### Plugins: generating speech

The **Qwen3-TTS Speech Generator** says what you write, in a voice made from a description of it, with Alibaba's Qwen3-TTS
1.7B VoiceDesign. Turn it on in **Window > Plugins** (it needs a graphics card with 4 GB of video memory, of any make); it
then opens from **Window > Generate Speech**, and by MCP (`generate_speech`, `generate_speech_status`).

* **First use:** the window's **Download** gets the model (2.3 GB) from Hugging Face into
  `%LOCALAPPDATA%/FoxEngine/Plugins/Qwen3TTS`, checks it, and goes on from where it was if it is stopped.
* **What to say:** up to about two and a half minutes at once, in English, Chinese, Japanese, Korean, German, French, Russian,
  Portuguese, Spanish or Italian.
* **Voice:** gender, age, pitch, timbre, accent, and in your own words who it is. **Start from a character** fills these in
  (a storyteller, a child, an old sage, an orc...).
* **Tone:** the emotion and its strength, pace, loudness, and in your own words how it is said.
* The description these make is shown below them; **Write the description myself** lets you change it freely.
* **A new voice each time:** many voices fit a description, and the seed picks one. Turned off, the same seed, text and
  description make exactly the same sound. With another text the voice stays alike, but is not surely the same.
* **Variation:** low is even and safe, high is livelier but may stumble.
* **Use the processor:** needs no video memory (it takes about 2.7 GB otherwise), for when the scene fills the graphics card or
  a laptop is on battery, where it is about as fast. Otherwise the graphics card is faster.
* **Takes:** each one made is listed. **Play** it, **Save...** it as `Sounds/Speech/<name>.wav` of the project (never over an
  older file; then choose it in a Sound component, or play it from a script), or **Use** its text, voice and seed again to
  go on from it. Takes that are not saved are deleted when the editor closes.

It runs as a program of its own, `FoxSpeech.exe` ([qwentts.cpp](https://github.com/ServeurpersoCom/qwentts.cpp) in
`ThirdParty/qwentts`, built with the solution), so its video memory is free again after each take.

### Scripting (C#)

Gameplay is written in C#: classes deriving from `Fox.Script` in `Scripts/*.cs`, run while the game plays. Give an
entity a **Script** component (Inspector > Add Component > Script, then **Add script...**, or **New script file** to
start one from a template). `Scenes/scripting-demo.json` has examples at work:

* `PlayerBall` rolls a ball with the MoveX / MoveY axes (W A S D), jumps with Jump (Space), and drops boxes with Drop (B).
* `FollowCamera` follows it with the game's camera.
* `Chaser` sends an agent after it.
* `Spinner` turns and bobs a box.

```csharp
using System.Numerics;
using Fox;

public class Spinner : Script
{
    public float degreesPerSecond = 90.0f;   // Public fields show in the Inspector, saved with the scene

    public override void OnUpdate(float deltaTime)
    {
        Entity.Rotate(Vector3.UnitY, degreesPerSecond * deltaTime);
        if (Input.GetKeyDown(Key.Space) && Scene.Raycast(Position, -Vector3.UnitY, 2.0f, out RaycastHit hit, Entity))
            Entity.Physics.AddImpulse(Vector3.UnitY * 5.0f * Entity.Physics.Mass);
    }
}
```

**Life:** `OnStart` once before the first update (when play starts, or when the script is added while playing), then
`OnUpdate(deltaTime)` every frame of game time (not while paused; scaled by the game speed). `OnStop` runs when play
stops or the script's entity goes. Scripts run first in the frame, before agents and physics.

**The API** (`Scripting/FoxScripting/Engine.cs`; vectors are `System.Numerics`):

| | |
| --- | --- |
| `Entity` | `Name`, `Active`, `Parent`, `Children`; `Position` / `Rotation` (world), `LocalPosition` / `LocalRotation` / `Scale`; `Forward` / `Right` / `Up`, `Translate`, `Rotate`, `LookAt`, `AimAt` (cameras); `Destroy`, `Duplicate`; `Has` / `Add` / `Remove` components; `GetScript<T>`, `AddScript`; `Entity.Find(name)`, `Entity.Create(name)` |
| Components | `Entity.Physics` (`Velocity`, `AngularVelocity`, `Mass`, `AddImpulse`, `AddForce`, `Layer`, `IsTrigger`), `Entity.Agent` (`Target`, `Speed`, `Arrived`, `Stop`), `Entity.Light` (`Color`, `Intensity`, `Enabled`), `Entity.Mesh` (`Visible`, `ShapeSize`: a shape's size, rebuilds the scene), `Entity.Camera` (`FieldOfView`, `Enabled`, `Priority`: of the enabled cameras the highest priority is looked through), `Entity.Volume` (`Density`, `Color`, `Glow`) |
| `Scene` (other scenes), `GameData` | `Scene.Load("level2")`, `Keep(entity)`, `Restart`, `Current`, `Loading`; `GameData.Set` / `Get` / `Add` (see *Switching scenes*) |
| `Scene` | `Spawn("ball" / "box" / "sphere" / "cube" / "plane" / "cylinder" / "cone" / "smoke" / "glowing smoke" / "agent" / "empty" / a model file, position)`, `Find`, `Raycast(origin, direction, maxDistance, out hit, ignore)` (physics bodies and the ground), `GameCamera` |
| `Screen` | The view through the camera looked through. `Size` (pixels), `PointToRay(point)` (a `Ray` from the camera through a point of the screen, e.g. `Input.MousePosition`), `FromWorld(point, out screen, out depth)` (where a world point is on the screen; false behind the camera), `Raycast(point, maxDistance, out hit, layerMask, ignore)` (what is under a point of the screen: picking) |
| `CameraPaths` | The scene's camera paths: `Play(name)` (that path, else the active one; it is what the game looks through while it plays, a cutscene, then the game's camera again), `Pause()`, `Stop()` (back to the start), `Seek(seconds)`, `IsPlaying`, `Time`, `Duration(name)`, `Exists(name)`, `Count`. The scripting demo's `CameraDirector` plays its Flyover path (C, X), picks under the mouse and at the screen's centre (click, V) and switches to an overview camera (Tab) |
| `Physics`, `Layers` | Queries (`Raycast`, `RaycastAll`, `SphereCast`, `BoxCast`, `CapsuleCast`, `OverlapSphere`, `OverlapBox`, `OverlapCapsule`) with layer masks (`Layers.Mask`, `NameToLayer`); events: `OnCollisionEnter` / `Exit`, `OnTriggerEnter` / `Exit` (see *Physics*) |
| `Input` | Named input: `GetAction` / `GetActionDown` / `GetActionUp("Jump")`, `GetAxis("MoveX")`, `GetVector("MoveX", "MoveY")` (see below); the keys themselves: `GetKey` / `GetKeyDown` / `GetKeyUp` (`Key.W`, `Key.Space`, ...), `GetMouseButton...`, `MouseDelta`, `MousePosition` |
| `Time` | `Delta`, `Elapsed`, `Scale`, `Frame` |
| `Debug` | `Log`, `Warn`, `Error` (to the console) |

**Switching scenes.** A script takes the game to another scene of the project with everything it should remember:

```csharp
GameData.Add("coins", 5);                      // Values that stay: numbers, strings, lists, your own classes
Scene.Keep(player);                            // Comes along, with all under it and its scripts running on
Scene.Load("cellar", at: "Entrance", keep: true);
```

* **`Scene.Load(scene, at, keep, fade, picture)`** fades to black, loads `Scenes/cellar.json` and fades in again (`fade` seconds,
  each way; 0: at once). While it loads the screen says `Scene.LoadingText`. The scripts of the scene left get `OnStop`;
  sounds stop, but music plays on unless the new scene starts its own. False when there is no such scene. `picture`: an
  image file over the whole screen instead of the black (cut to its shape; the game fades into it and out of it).
  `LoadingText` then shows only if it was set, as such pictures mostly say it themselves.
* **`keep: true`:** the scene left waits just as it is (opened doors, collected things, its scripts with their fields),
  and the next `Scene.Load` of it continues there. Without it, it starts over from its file. `Scene.IsWaiting(scene)`,
  `Scene.Forget(scene)`. Speeds of moving bodies are not kept, and broken destructibles are whole again.
* **`Scene.Keep(entity)`:** it comes along to every scene from then on; handles to it stay valid, and `OnStart` and
  `OnStop` are not called. It is placed at the entity named `at` (the first kept one), or takes the place of an entity
  of its own name there, so every level can have a Player to try it out alone.
* **`GameData`** holds values by name until play stops (it is not saved to disk).
* **`OnSceneChanged(scene)`** tells the scripts that came along, or waited, that the game is there now. What shows the
  mouse pointer (`Input.PointerFree`, `Cursor`) starts over in a new scene.

Stopping play always brings back the scene being edited, with its unsaved changes
(`Scene/Raytracing/MainRayTracingSceneSwitch.cpp`).

**Input actions.** Scripts ask for what the player means rather than which key it is:

* **Actions** are buttons: `Input.GetActionDown("Jump")`.
* **Axes** run from -1 to 1 between a negative and a positive key: `Input.GetAxis("MoveX")`.
  `Input.GetVector("MoveX", "MoveY")` gives a direction no longer than 1, so diagonals are not faster.

The **Input Actions** window (Window menu) maps them to keys and mouse buttons:

* **Add a key:** **+ key**, then press the key (Escape cancels).
* **Add a mouse button:** **+ mouse**.
* **Remove a binding:** click it.
* **Rename:** edit the action's or axis's name.

Several bindings per action are fine (Fire: the left mouse button or Return). The mapping is the project's, saved to
`Settings/Input.json` as key names (`"Space"`, `"Left Shift"`, `"Mouse Left"`) whenever it changes.

The defaults are:

| | |
| --- | --- |
| Actions | Jump (Space), Fire (left mouse, Return), Interact (F), Sprint (Left Shift), Blast (Q), Drop (B) |
| Axes | MoveX (D / A and the arrows), MoveY (W / S and the arrows) |

**Reset to defaults** brings them back. A name the mapping does not have is reported once in the console.

While the game plays, the keyboard belongs to it: the editor keeps only `E`, `Escape` and the F keys. Outside edit
mode the mouse is captured and `Input.MouseDelta` is how it moves.

**Hot reload.** Saving any file in `Scripts/` recompiles them all (a few hundred milliseconds), also while the game
plays: running scripts move to the new code with their fields (public and private) as they were, and get
`OnReload`. With compile errors (shown in the console and in the Inspector's Script section, with file and line),
the scripts keep running as they were. A script that throws is stopped (the exception and its stack, with line
numbers, go to the console) until its file is saved again. **Play > Reload Scripts** reloads by hand.

**How it works:**

* **Hosting:** the engine starts .NET 10 in its own process through the hosting API (`Scripting/ScriptHost`, which
  finds `hostfxr` as `nethost` would). It loads the scripting host `Scripting/FoxScripting`, built with the engine
  into `x64/<Configuration>/Scripting`.
* **Compiling:** the host compiles `Scripts/*.cs` with Roslyn, the C# compiler that comes with the .NET SDK. Each
  compile goes into an assembly of its own in a collectible load context, which the next reload replaces and unloads.
* **Calls:** both directions are tables of plain function pointers (`Scripting/ScriptApi.h`, mirrored by
  `Native.cs`), with no marshalling layer. Entities cross as 64 bit ids that stop being valid when the entity is
  destroyed.
* **Fields:** the Inspector reads each class's public fields (`float`, `int`, `bool`, `string`, `Vector3`) and their
  defaults from the host. A scene stores only the values that differ, as text.
* **Editing in an IDE:** `Scripts/Scripts.csproj` gives IntelliSense and errors as you type. The engine does not use
  it.
* **Requirements:** the .NET 10 SDK to build. Without a .NET runtime the engine runs with scripts off, and says so in
  the console and the Inspector.

**Limits:**

* A new mesh (`Spawn`, `Duplicate`, adding a Mesh) makes the scene rebuild once, a short pause. For things that
  appear often (shots, pickups), keep hidden ones ready and show them (`Active`, `Mesh.Visible`).
* Script fields cannot refer to entities directly; use names and `Entity.Find`.

### Physics

Rigid bodies with [Jolt Physics](https://github.com/jrouwe/JoltPhysics) (v5.3.0, MIT, vendored in
`ThirdParty/JoltPhysics`; `Scene/Physics` keeps its headers to itself). Give an entity a **Physics** component
(Inspector > Add Component, or **Physics > Add Body to Selection**), or make one from **Create > Physics** (a ball, a
metre box), then **Play** (`F5`, see *Play mode*). Bodies fall, collide and come to rest; their entities' transforms follow,
and everything rendered with them moves as the gizmos would move it. `F5` again stops, and every entity goes back
where it was. Saving while it plays saves the scene as it was before; loading a scene stops it.

| Motion | |
| --- | --- |
| Dynamic | Falls, collides, floats. Moving it with the gizmo while it plays puts it there and throws it with the speed it was moved at |
| Kinematic | Follows its entity's transform (the gizmo, a parent) and pushes dynamic bodies out of the way |
| Static | Stays where it was when physics started |

| Shape | |
| --- | --- |
| Auto | A sphere mesh's sphere; a cube's box (a plane's a thin box); a cylinder's or cone's convex hull; a model's convex hull (moving) or its triangles (static); a tree's trunk (a capsule as thick as its middle); otherwise the box |
| Box, Sphere, Capsule | Their sizes (and a centre offset) in the entity's space: its world scale scales them |
| Convex hull | Around the model's vertices (at most 256 corners), its parts where its glTF nodes put them (as rendered); kept while the scene lives, so playing again is quick |
| Triangle mesh | The model's triangles (without displacement, placed by its glTF nodes): exact, for static and kinematic bodies only (it has no inside) |

**Collision layers.** Every body is on one of 16 layers (**Layer** in its Physics component). The Environment window's
**Collision layers** names them (Default, Ground, Player, Enemy, Projectile, Trigger, Debris to start with; the
ground plane or terrain is on Ground) and has a matrix of which layers collide with which. The matrix applies at
once, also while playing. Bodies that do not move never collide with each other. Scripts can move a body to
another layer while playing (`Entity.Physics.Layer`).

**Triggers.** A body with **Trigger** on collides with nothing and notices what enters and leaves it (a Jolt
sensor; a static trigger notices static and kinematic bodies too). Queries pass through triggers unless asked
(`hitTriggers`).

**Events.** Scripts on a body's entity get:

* `OnCollisionEnter(Collision)` and `OnCollisionExit(Collision)`. `Collision.Other` is the other entity (None for the
  ground); `Point`; `Normal` points away from the other; `Speed` is how fast they closed in.
* `OnTriggerEnter(Entity)` and `OnTriggerExit(Entity)`, both for the trigger and for what entered it.

The events are collected while the physics steps run (on Jolt's threads) and handed to the scripts at the end of
the physics update. A pair touching in several places (a mesh's triangles) begins and ends once. Bodies falling
asleep while touching do not end their contact, and waking does not begin it again.

**Queries** (`Fox.Physics`, while playing; the ground only otherwise). Each takes a layer mask (`Layers.Mask("Ground",
"Enemy")`), an entity to ignore (usually yourself) and whether triggers count:

| Query | |
| --- | --- |
| `Raycast` / `RaycastAll` | The first body along a ray / every one, nearest first (one hit per body): entity, point, normal, distance |
| `SphereCast`, `BoxCast`, `CapsuleCast` | The shape swept along a direction: the first thing it touches |
| `OverlapSphere`, `OverlapBox`, `OverlapCapsule` | The entities whose bodies the shape touches |

`Scenes/scripting-demo.json` shows them: a goal zone (a trigger with `GoalZone`) glows while the player is in it.
`PlayerBall` logs hard landings (collision events), checks the ground with a raycast, and blasts nearby bodies away
with Q (an overlap).

The ground is the terrain (a 512 x 512 height field resampled from it) or the ground plane. Mass comes from
**Density** and the shape's volume unless **Mass** is set; friction, bounciness and damping are per body;
**Continuous collision** sweeps fast, small bodies so they do not pass through others. Steps are a fixed 1/60 s
(at most seven a frame: down to 10 fps it keeps up), on Jolt's job system threads.

**Water**: a dynamic body that **Floats** is lifted by the water it displaces (the plane of the surface under it,
tilted with the waves), slowed by **Water drag** and carried by the flow. Its buoyancy is water's density over its
own: lighter than 1000 kg/m^3 floats, heavier sinks. The surface, its tilt and the flow come from the simulation,
read back every frame (a few frames late). Hitting the water makes a splash as deep as the impact is hard (with its
foam and spray), and a body moving through the surface leaves a wake. The water does not flow around bodies: they
stir it only through these splashes.

### Destruction

Chaos-style destruction (after Unreal's Chaos): a **Destructible** component turns its entity into a box fractured in
advance into convex Voronoi pieces (`Scene/Fracture.h`), drawn together as the whole box. Create > Destructible makes
a wall, pillar, crate or glass pane.

- **Clusters and connectivity**: while playing, pieces are held in clusters, each one rigid body (a compound of the
  pieces' hulls). Pieces connect where they share a face. At first the whole box is one cluster: static when
  **Anchored** (pieces on its bottom hold it, like a wall), else dynamic (a crate).
- **Strain**: damage (hits, explosions, scripts) strains the pieces it reaches, falling off over its **Damage spread**.
  A piece strained past its **Strength** breaks off. Pieces of the same **Chunk** that break at once and touch fly as one.
  A hit's damage is its momentum (kg m/s, above **Softest hit**) times **Impact damage**.
- **Splitting**: what is left splits wherever it no longer connects. Parts still on an anchor stay put, and the rest
  fall as clusters of their own, keeping their motion. Falling clusters break further when they land hard.
- **Debris**: single pieces break no further, and they shrink away after their **Debris lifetime**.
- **Looks**: **Outside** and **Inside** (broken faces) materials and textures. Normal and roughness maps next to an
  albedo are found by name. Inside faces show only once the box has broken, so intact glass has no crack lines.
- **Scripts**: `Entity.Destructible` has `Damage(point, amount, radius)`, `BreakAll()`, `Repair()`, `Pieces`,
  `BrokenPieces`, `Clusters`, `IsIntact`, `Strength` and `Anchored`. `Destruction.Explode(point, radius, damage, speed)`
  damages every destructible around the point and throws every dynamic body within reach. `OnBreak(BreakInfo)` tells a
  script how many pieces broke off and where. `Scene.Spawn` makes "destructible wall / pillar / crate" and "glass pane".

Demos (play with F5; the mouse turns the camera):

- `Scenes/destruction-demo.json`: a brick wall, a concrete wall, pillars, crates and a glass pane.
- `Scenes/glass-demo.json`: five tinted glass panes in front of a concrete wall.

Both use `Scripts/Demolisher.cs`: left click fires a cannonball through the crosshair, right click sets off an
explosion, B breaks apart what you aim at, and R repairs everything. `Breakable.cs` reports breaks, and
`OrbitCamera.cs` moves the camera.

### Skinning and animation

A **Model** whose `.glb` has a glTF skin (a Blender armature) is rigged: it is drawn as a skinned mesh that the GPU
deforms every frame, and its BLAS is refitted. Parts parented to a bone (a hat on the head) follow that bone rigidly.
Only opaque materials can be skinned, so glass on a rigged model is drawn opaque.

Animations live in separate **`.foxanim`** files, one clip per file. They are JSON, and the format is described in
`Animation/FoxAnimationFormat.md`. A clip keys each joint's local translation, rotation (quaternion x y z w) and
scale, like glTF nodes. It does not store matrices, because transforms can be interpolated and blended cleanly
while matrices cannot. Keys are evenly spaced at the clip's `fps` unless a channel gives its own `times`. Joints are
matched by name, so a clip plays on any rig that has the same bone names. A clip can also have named **events** at
given times, such as footsteps.

- **Animator** component (Add component > Animator): the clips the entity can play, a **Start clip** and
  **Play on start**, **Speed** and the cross-**Fade** time. With **Preview in editor**, it also plays in edit mode.
  The inspector plays and pauses clips, has a time slider, and lists the rig's joints.
- **Scripts**: `Entity.Animator` has `Play(clip, fade)`, `PlayLoop`, `PlayOnce`, `Stop(fade)` (back to the rest
  pose), `Pause`, `Resume`, `Time`, `Duration`, `Speed`, `Clip`, `ClipName(i)`, `JointName(i)` and
  `GetJoint(name, out position, out rotation)` (a joint's world transform, to attach things to hands). A clip's events
  call `OnAnimationEvent(name, clip)` on the entity's scripts.
- **From Blender**: export the rig and mesh as `.glb` (Animation off), then turn the actions into clips with
  `python Tools/glb_to_foxanim.py Character.glb Animations/Character/ [--events events.json]`, run on a `.glb`
  exported with Animation on. `Tools/make_mannequin.py` (`blender --background --python ...`) builds the demo's
  mannequin, its rig and its four clips.

- **State machine** (Animator > **State machine**, saved with the scene): while **Use the state machine** is on, its
  states choose what plays, instead of the start clip.
  - **States:** a state plays one clip, or blends several clips by a parameter. A 1D blend uses each clip's
    threshold, for example Walk at 1.1 and Run at 4.6 by Speed. Blended clips play in step (each the same share of
    its cycle), so the feet stay together. Past the last threshold the clips play faster, so a run keeps up.
  - **Transitions:** go from a state (or any state) to another when all their conditions hold, cross faded. A
    condition compares a parameter (`>`, `<`, is true, is false, or a trigger that is used up when taken). An **exit
    time** waits until the state has played that many cycles.
  - **Parameters:** scripts set them with `Animator.SetFloat`, `SetBool` and `SetTrigger`; `PlayState` jumps to a
    state, and `State` says which one plays. The **Speed parameter** (default `Speed`) is set every frame to how fast
    the entity moves over the ground, so idle, walk and run follow whatever moves it (a Nav Agent, physics, a
    script). A script that plays a clip itself pauses the state machine until `PlayState`.
- **Mixamo and other rigs**: `python Tools/retarget_foxanim.py Clip.foxanim SourceRig.glb Target.glb Out.foxanim
  [--map mixamo] [--name Run] [--in-place]` retargets a clip onto a rig with other bone names and another rest pose.
  - **The map:** the `mixamo` map takes `mixamorig:*` bones onto the Fox names. Each bone's turn from its rest pose
    is carried over in world space, after the target bone is turned to point as the source bone does at rest (a
    T-pose onto an A-pose). Ears, tails and other bones that are not mapped keep their rest pose.
  - **The hips:** their travel is scaled by the rigs' hip heights.
  - **From Mixamo:** download FBX, import it into Blender and export a `.glb` with Animation on. Then run
    `glb_to_foxanim.py` on it, then this tool (the source rig is that same `.glb`).
  - **Example:** `Animations/HyperFox/Run.foxanim` is Mixamo's run on HyperFox
    (`Animations/Source/running.glb`, `Animations/Mixamo/Run.foxanim`). Angry, Yelling, CastingSpell, Dying and
    OpeningChest are converted the same way: Mixamo-rig clips in `Animations/Mixamo/`, retargeted ones in
    `Animations/HyperFox/` (Dying, CastingSpell and OpeningChest play once, the others loop).

Demo: `Scenes/animation-demo.json`. Four mannequins play Idle, Walk, Dance and Wave. On the one named Mannequin, keys 1-4 switch
clips with a cross fade, Space pauses, F and G change the speed, and R returns to the rest pose
(`Scripts/AnimationDemo.cs`). The walker circles the scene and counts its footstep events (`CircleWalker.cs`), and a
glowing orb follows a hand joint (`JointFollower.cs`).

Demo: `Scenes/hyperfox-run.json`. HyperFox has a state machine: **Idle**, and **Move**, which blends Walk and Run
by speed. Click the ground and it walks there; double click and it runs (`Scripts/ClickToRun.cs` sets the Nav
Agent's target and eases its speed up and down). The animation follows the speed it actually moves at.

### Faces: expressions, talking, blinking and eyes

A **Face** component (Add component > Face) moves a model's morph targets (shape keys) as a face. Its weights go on top
of the Morph component's, and the model needs no clips for it.

- **Expressions:** named sets of target weights: Neutral, Happy, Laughing, Sad, Angry, Surprised, Scared, Sleepy and
  Suspicious, or your own. The face blends into the one shown over its **Blend time**, at its **Weight**.
- **Talking:** a line of text becomes visemes, mouth shapes from its letters: A (ah), E (ee), O (oh), U (oo), M (m b p,
  lips closed), F (f v) and L (l t d n s). Vowels are held longer and stressed a little unevenly, and spaces, commas
  and full stops pause. The line takes its letters at the **Speech rate** (letters a second), or is stretched over a
  given duration. **Mouth** scales how far the jaw and lips move, and **Mouth smoothing** is how long a shape takes to
  form. There is no audio analysis: the mouth follows the text, so give a voice line's duration for it to keep in step.
- **Blinking:** the blink targets close now and then by themselves (**Interval**, **Blink length**, **Jitter**). An
  expression that half closes the eyes (Sleepy) keeps them that closed between blinks.
- **Eyes:** the eyeballs turn to a **Gaze** (yaw to its left, pitch up, in degrees), or follow what they **Look at**: an
  entity (another face's eyes if it has one) or `Camera`, the view. They follow the head as it moves, turn at
  **Eye speed**, and make small quick **Darts** around where they look. The eye targets (one per direction, at 1 as
  far as the **Eye ranges**) are found by name: EyesLeft, EyesRight, EyesUp and EyesDown, or ARKit's eyeLook ones.
- **Defaults:** when the face is added, its expressions, visemes and blink targets are made from the model's targets
  by name. It knows the names of this engine's fox (JawOpen, MouthWide, MouthRound, Smile, Frown, BrowsUp, BrowsAngry,
  BlinkL, BlinkR, EyesLeft, EyesRight, EyesUp, EyesDown) and ARKit's (jawOpen, mouthStretchLeft, mouthPucker,
  mouthSmileLeft, mouthFrownLeft, browInnerUp, browDownLeft, eyeBlinkLeft, eyeLookOutLeft, ...). Every pose can be edited in the inspector, and **Defaults for its targets** makes
  them again. With **In editor** on, the inspector's **Say** button tries a line in edit mode.
- **Cutscenes:** an **Expression** event shows an expression (Weight, Fade: the blend time). A **Talk** event says its
  line (Duration 0: at the speech rate; Intensity), and with a **Subtitle speaker** the line also shows as a subtitle
  while it is said. An **Eyes** event makes the eyes follow its **Look at** (an entity or Camera), or, with none, turn
  to its **Gaze**. Skipping a cutscene shows its last expression at once and stops the talking.
- **Scripts:** `Entity.Face` has `SetExpression(name, weight)`, `Say(line, seconds)`, `StopTalking()`, `IsTalking`,
  `LookAt(entityName)`, `StopLooking()` and `Gaze(yaw, pitch)`. A face is added, with the defaults, if the entity has none.
- **MCP:** the `face` tool shows an expression, says a line or stops talking, turns or points the eyes (`gaze`,
  `look_at`), and lists the face's expressions.

The model `Models/Hyperfox_character_enhanced_face.glb` is the rigged enhanced HyperFox with a mouth that opens: lips,
a mouth cavity, teeth and a tongue, eyelids, and the thirteen fox targets above. Its eye targets turn the middle of
each eyeball (the iris) over the eye's sphere while its rim stays still, 22 degrees sideways, 13 up and 15 down. Its
face is calmer than the original's (upper lids opened, inner brows lifted, a slimmer muzzle and smaller nose, a thin eye
liner), and its leather and cloth carry finer detail: grain and creases on the leather, a weave on the shirt and
trousers, in the colour, normal and roughness maps. Morph targets are stored only for the
vertices and targets that move them (see Skinning and the tree in the wind), which keeps its 2.5 million vertex mesh (fur
included) small on the GPU.

Demo: `Scenes/face_cutscene.json`. Press Play: the "The fox talks" cutscene plays close-ups of Repyh saying five lines
with subtitles. He turns suspicious, happy, surprised, angry and laughing between the lines, and blinks on his own. He
looks you in the eye while he talks, glances away to think, and in a close-up his eyes dart about at a sound.

### Navigation

Agents walk from where they are to a target over the ground (the terrain or the ground plane), on paths found with A*.
Give an entity a **Nav Agent** component (Inspector > Add Component, or **Physics > Add Nav Agent to Selection**), or
make one from **Create > Navigation > Agent** (a ball with a nose, facing +z). Select it and **Shift + click** the
ground: it plans its way there at once and the way shows in the view (cyan; orange when the target cannot be reached
and it goes as near as it can). **Play** (`F5`, with physics) walks it: it turns towards each turn of the path as
fast as its turn rate lets it, slowing while it turns, keeps the height above the ground it started at, and faces
where it walks (or tilts with the slope too). Shift + click while playing sends it somewhere else from where it is;
stopping puts it back.

The ground is a grid of square cells (**Grid cell**, 0.5 m; at most 1024 a side) around the way (30 m or half its
length beyond its ends, within the terrain if there is one; the whole terrain when there is no way through that
part). A cell is blocked by:

* meshes standing into the space it walks through: higher above the ground than its **Step** and lower than its
  **Height** (it walks under a high bridge or a roof's eaves, over a low kerb). Models block by their triangles
  (without displacement, placed by their glTF nodes as they are rendered): every triangle blocks the cells it covers
  from above where it is at a height in the way, so walls block and open doors do not. Spheres block by their sphere,
  trees by their trunk, physics bodies where they are when it plans. Other agents do not block (they move).
* water deeper than it **Wades to** (the simulated surface where there is one).
* terrain steeper than its **Steepest slope**, whichever way it would cross it: straight up, slantwise or along it.

Blocked cells grow by the agent's **Radius** (not steep ground: it may stand right beside a cliff). A step to one of the eight neighbours climbs no steeper than the
**Steepest slope**, or no higher than a **Step**; steps cost their length along the ground, more uphill. The cells
A* finds are then straightened: the path goes straight wherever the ground between two of its points is walkable,
so it turns only at corners. An agent standing in something (or a target in something) starts from (or aims at) the
nearest open cell. What an obstacle
fills is remembered until it moves, so only the first plan near something with many triangles costs much (tens of ms);
after that a plan takes about 1 ms. Small models that keep moving (an item turning in the air) block by their box
until they come to rest.

Where there is no way near by, the whole terrain is searched for a longer one: while playing on another thread, the
agent walking on as near as it can get until that is ready (a few frames).

In edit mode an agent plans again when it is moved, once moved meshes have stood still a moment, after a terrain
stroke, and with **Plan again**. While playing it plans again (at most once a second) when something other than an
agent moved: a body falling or rolling into its way. The selected agent shows its blocked cells within 15 m (red dots); **Physics >
Show Agent Paths** hides the overlay. An agent with a dynamic Physics body moves it as a kinematic one, pushing what
is in its way. Agents do not avoid each other.

The code: `Scene/Navigation` (the grid, A* and straightening), `MainRayTracingSceneNavigation.cpp` (the grid from the
scene, and walking).

### Leaves, alpha testing and opacity micromaps

The tree's thinner branches (level 2 and up) carry leaf cards: two along each branch segment, and one at each tip.
About 800 cards in all, about 130 000 triangles. Each card shows `leaf-albedo.png`, an oak twig, and is cut out by
the texture's alpha. Each card is weighted to the bone of the branch it grows from, so it sways with it. The cards are
subdivided 8 × 10, droop towards their tip, and are displaced by the leaf height map. They use every leaf texture:

| Texture | Use |
| --- | --- |
| `leaf-albedo.png` | Base colour; its alpha cuts the card out (alpha cutoff 0.5) and builds the opacity micromaps |
| `leaf_normal.png` | Normal map, DirectX convention (green down) |
| `leaf-roughness.png`, `leaf-metallic.png`, `leaf_ambient_occlusion.png` | Packed into one texture: R occlusion, G roughness, B metallic |
| `leaf_displacement.png` | Card relief; stored inverted relative to the normal map, so the height used is 1 − value |

The normal map convention and the inverted displacement were found by comparing the slopes of the height map with the
normal map, in the data rather than by eye.

**Alpha testing.** A material with `alphaCutoff > 0` is alpha tested. Its geometry is built without the opaque flag,
so rays run the any-hit shader (`Shaders/any_hit.slang`), which discards hits where alpha is below the cutoff. Shadow
ray queries test such candidates themselves. Leaves therefore cast dappled shadows.

**Opacity micromaps.** Calling the any-hit shader for every leaf candidate is slow, so each alpha tested triangle also
gets a 4-state opacity micromap (`Graphics/Vulkan/Raytracing/OpacityMicromap`):

* **Subdivision:** the triangle is split into micro-triangles about 2 texels across (4^7 = 16 384 per triangle on the
  cards).
* **Classification:** each micro-triangle is sampled densely against the alpha. It is marked opaque or transparent if
  all samples agree, and *unknown* if it straddles a leaf's outline.
* **Effect:** the hardware accepts opaque and skips transparent micro-triangles by itself. Only unknown ones run the
  any-hit shader.

Micro-triangle order follows the reference function in the Vulkan specification. The builder checks that every
micro-triangle index is used exactly once.

Triangles with identical texture coordinates share a micromap entry, and triangles that are entirely opaque or
transparent use a special index with no data. All 130 560 leaf triangles therefore need only 100 entries (1.6 MB).
Micromaps live in barycentric space, so they stay valid while the branches bend and the acceleration structure is
refitted.

On an RTX 5090, with leaves filling part of the view, the micromaps take about 10–15% off the trace pass. Set
`FOX_NO_OPACITY_MICROMAPS=1` to compare (alpha testing then all happens in the any-hit shader; the image is the same).
GPUs without the extension use that path automatically. Any glTF material can use the same machinery: set its
`alphaCutoff`, and give the scene the texture's alpha with `RayTracingScene::SetAlphaMask`.

Not modelled yet: light passing through leaves (translucency), so backlit leaves look darker than real ones.

### Editing the scene

Press `E` for edit mode: the mouse pointer appears and the window title shows the gizmo mode and the selection.

Edit mode has a menu bar (File, Edit, Create, Window, Render, Camera, Help), a status bar at the bottom and, at
first, only the **Hierarchy**. The rest open from the **Window** menu; the **Inspector** also opens when something is
selected. Windows go where they belong around the view: Hierarchy on the left, Inspector on the right, the tool
windows (Environment, Trees, Terrain, Camera Paths) beside it, the Content Browser along the bottom.
**Window > Reset Layout** puts them back, and a new window size (`T` fullscreen) does too.

| Input | Action |
| --- | --- |
| `F1` | **Find a command**: type part of any menu command's name (`light`, `save`, `trees`, `denoiser`...), Up / Down to choose, Enter to run. The field at the right of the menu bar does the same with the mouse |
| `Ctrl+Space` | **Content Browser** on / off: `Models/`, `Materials/`, `Scenes/`, `Textures/` and `Fonts/`. Double-click a model to add it in front of the camera, or drag it onto an entity in the Hierarchy to add it as that entity's child. Drag a material (`.foxmat`) onto an object in the view, or onto an entity in the Hierarchy, to give it that material: a label at the mouse names what it will go on (a part of a model gives the whole model the material). Double-click a material to open it in the Material Editor, a scene to open it |
| `Ctrl+S` | Save the scene |
| `Ctrl+D` | Duplicate the selected entity |
| `M` | Mesh paint brush on / off (see *Instanced trees and mesh painting*) |

**Help > Controls** lists every key. Both `F1` and `Ctrl+Space` switch on edit mode when it is off.

| Input | Action |
| --- | --- |
| Left click | Select the entity under the pointer (the ground cannot be selected) |
| `Z` / `X` / `C` | Move / rotate / scale gizmo |
| Drag an arrow | Move along that world axis; the center square moves in the view plane |
| Drag a ring | Rotate about that world axis |
| Drag an axis | Scale along that axis of the object; the center square scales uniformly |
| `Ctrl` while dragging | Snap to 0.25 m, 15° or 0.1x steps |
| Right mouse + drag | Look around (`W` `A` `S` `D` `R` `F` still move) |
| `Delete` | Delete the selected entity and everything under it |
| `K` | Add a camera path key from the view |
| `B` | Terrain brush on / off (left mouse on the terrain sculpts or paints, `Ctrl` inverts, `[` `]` radius) |
| `E` | Leave edit mode |

Each entity rotates and scales about its origin, in world space; a child's local transform is set to match.
`SceneGraph::SetLocalTransform` / `SetWorldTransform` move entities from code too.

How it works: the path tracer reports the object seen at the clicked pixel (`gPickResult` in `raygen.slang`), read back
once that frame finishes. When an object moves, the top level acceleration structure is rebuilt that frame
(microseconds: one instance per object), its lights follow it, and every instance's motion since the previous frame
goes to the shaders, which add it to the motion vectors of directly visible surfaces. The gizmos are 2D triangles
drawn over the tone mapped image (`Editor/TransformGizmo`, `Graphics/Vulkan/OverlayRenderer`).

### Scene graph and components

The scene's content is a tree of entities (`Scene/SceneGraph`) with components (`Scene/ECS`): a small
entity-component system whose registry keeps each component type in a packed array (a sparse set).

| Component | What it does |
| --- | --- |
| Transform | Position, rotation and scale relative to the parent (the world for a root). Every new entity has one |
| Mesh | The entity is rendered: a glTF model, a sphere or a generated tree. **Rendered** off hides it without a rebuild |
| Light | The entity gives light: directional (the sun), point, spot or area. It shines along the entity's -Z axis; point and spot lights are where the entity is. **On** off darkens it without a rebuild. **Area** (Create > Light > Area Light): a glowing rectangle of **Size** (m, along the entity's X and Y) whose surface has the radiance **Colour** x **Intensity**; it is seen, reflected and sampled as a light (its two triangles are importance-sampled emissive triangles), glows towards -Z only unless **Two-sided**, and a click on it selects it. Moving, resizing, recolouring or switching it on and off needs no rebuild |
| Decal | An image projected onto whatever surfaces pass through the entity's **Box** (width X, height Y, depth Z), along its -Z, wrapping round corners and curves (Create > Decal). Its alpha cuts it out; it paints the **Tint**ed colour, optionally **roughness** (a glossy puddle) and **metallic**, and bumps from a **Normal map**, fading on surfaces turned past its **Max angle** and towards the box's front and back (**Depth fade**). Ray traced at every hit: seen in reflections, lit like the surface. Higher **Layer**s paint over lower ones; up to 256. Moving or editing one needs no rebuild. `Scenes/decal-demo.json`: a scorch mark with a crater normal map, a reflective puddle, a road arrow and the Fox Engine logo wrapped round a ball (`Textures/decals/`) |
| Water | A body of water, simulated and refracting (see *Water*) |
| Physics | A rigid body, simulated while physics plays (see *Physics*) |
| Nav Agent | It walks over the ground to a target on a path found with A* (see *Navigation*) |
| Volume | A puff or box of smoke that light scatters in, optionally glowing (see *Volumetrics*) |
| Camera | The game looks through it while it plays (see *Play mode*) |
| Script | C# scripts that run on it while the game plays (see *Scripting*) |
| Prefab | It is an instance of a prefab: what is under it comes from the prefab, with its own overrides (see *Prefabs*) |
| Sound | It plays a sound from where it is, or background music (see *Audio*) |

Every scene starts with a **Sun** entity (a directional light): turn it to move the sun, or use the light's
**Direction** and **Elevation**. Its **Size** (apparent radius in degrees) softens the shadows; a point or spot
light's **Bulb radius** does the same. Point and spot intensity is the irradiance 1 m away, falling off with the
square of the distance; a spot is full inside its inner angle and fades out towards its outer angle. Lights have no
geometry: they are not seen directly or in mirrors, only by what they light. Adding or removing a light rebuilds the
scene once (room in the light buffer); anything else about a light (moving it, colour, type) needs no rebuild.

Every entity also has a name and an **active** flag; an inactive entity hides everything under it. A child moves,
turns and scales with its parent. In edit mode:

| Window | What it does |
| --- | --- |
| **Hierarchy** | Every entity as a tree. Click to select (the same selection as clicking in the view). Double-click to fly the camera to it, framing it and everything under it (also **Camera > Focus on Selected**; steering the camera stops the flight). Drag onto an entity to make it a child, onto the top or bottom edge of one to place it before or after, onto the empty space below to make it a root. Right-click: create an empty child, duplicate (`Ctrl+D`), unparent, active, hide in editor, delete. The **eye** at the start of a row hides that entity and everything under it while you edit, e.g. a UI in the way of the 3D view, and shows it again; **Hide UI** does it to the whole screen UI at once, and **Show All** brings everything back. The game still shows what is hidden, and hiding is not saved with the scene. **+ Create**: an empty entity, a sphere, a tree or a light |
| **Inspector** | The selected entity: active, name, and each component in a section (transform with Euler angles in degrees, the mesh's type, file, sphere material). **Add Component** adds one; a section's close button (or right-click on Transform) removes it |

Adding a component type (physics, audio, ...) takes its struct in `Scene/ECS/Components.h`, an inspector entry in
`COMPONENT_EDITORS` (`Editor/SceneGraphEditor.cpp`), a save entry in `COMPONENT_SERIALIZERS` (`Scene/SceneFile.cpp`)
and a system that acts on it, stepped from `MainRayTracingScene::Update` like the mesh sync.

How it works: rebuilding the scene places every entity with a mesh as a ray tracing scene object, at its world
transform. Each frame the graph's world transforms are updated and objects whose entity moved (or was shown or
hidden) follow, through the same path as the gizmos. Adding or removing a mesh, or changing its type, file or sphere,
rebuilds the scene; trees only rebuild the trees.

### Scene files

Nothing is built into the code: the scene starts from `Scenes/default.json` (relative to the working directory), and
without that file it starts empty, with only the ground and the sun. In edit mode:

| Where | What it does |
| --- | --- |
| **File** menu | New Scene, Open Scene (the Content Browser's `Scenes/`), Save Scene (`Ctrl+S`, with the current view), Save Scene As. Save to `Scenes/default.json` to change what the renderer starts with. The scene's file shows in the status bar |
| **Create** menu | Empty entities, a model (the Content Browser's `Models/`, optionally with displacement from its normal maps), spheres with a glass, frosted glass, chrome, gold, plastic, glowing or mirror material, a tree, and lights. New entities stand on the ground 12 m in front of the camera |
| **Environment** window | Ground (height, colour, roughness). The sun is an entity with a Light component |

The format (`Scene/SceneFile.cpp`), every value optional, defaults filled in for what a file leaves out:

```json
{
  "version": 4,
  "camera": { "position": [29, -2.6, 17], "target": [4, -0.6, -3] },
  "environment": { "ground": true, "groundHeight": -3.73 },
  "entities": [
    { "name": "Cabin", "active": true, "parent": -1,
      "components": {
        "transform": { "position": [20, 0, 0], "rotation": [0, 90, 0], "scale": [1, 1, 1] },
        "mesh": { "type": "model", "file": "Models/cabin.glb", "displacement": false } } },
    { "name": "Glass ball", "parent": 0,
      "components": {
        "transform": { "position": [1, -2.53, 10] },
        "mesh": { "type": "sphere", "radius": 1.2,
                  "material": { "color": [1, 1, 1], "roughness": 0, "transmission": 1, "ior": 1.5,
                                "attenuationColor": [0.8, 0.94, 0.9], "attenuationDistance": 2 } } } },
    { "name": "Tree 1", "components": { "transform": { "position": [14, -3.73, 12] },
                                         "mesh": { "type": "tree", "asset": 0 } } },
    { "name": "Sun", "components": { "transform": { "rotation": [-13, 61, 0] },
                                     "light": { "type": "directional", "color": [1, 0.58, 0.3], "intensity": 18, "angularRadius": 1.2 } } },
    { "name": "Lamp", "components": { "transform": { "position": [18, 1, 4] },
                                      "light": { "type": "spot", "intensity": 50, "radius": 0.05, "innerConeAngle": 20, "outerConeAngle": 30 } } }
  ],
  "treeAssets": [ { "shape": {}, "look": {}, "wind": {} } ]
}
```

Entities are listed parents first; `parent` is the index of the parent in the list (`-1` or none: a root), and a
child's transform is relative to its parent. An entity without `"transform"` has no Transform component. Version 1
files (`"models"`, `"spheres"` and `"trees"` lists) still load, as root entities, and files before version 3 have
their environment's sun (`"sun"`, `"sunDirection"`, ...) turned into a Sun entity. Rotations are Euler angles in
degrees. A tree's `shape`, `look` and `wind` hold everything the Trees window edits
(saved in full, so a file shows every parameter). Adding, removing or loading rebuilds the scene's acceleration
structures; models already loaded once are kept in memory, so this takes about half a second with two cabins (the
first load of a model with displacement on takes a few seconds).

### Terrain

In place of the flat ground plane the scene can have a terrain: **Terrain instead of the ground plane** in the
**Terrain** window (edit mode). It starts flat at the ground height, all grass, 400 m across with a height every
0.78 m (513 x 513) and a 1024 x 1024 blend map; **Size** changes those (the existing shape and paint are resampled).
`Scenes/terrain.json` is a small example.

**Brush** (left mouse on the terrain while *Brush on* is ticked, `B`): a round dab with a smooth edge, applied for as
long as the button is held. *Raise* / *Lower* (meters per second at the center, `Ctrl` swaps them), *Smooth*,
*Flatten* (to the height where the stroke started) and *Paint* (one of the layers). *Hardness* keeps full
strength further out before the soft edge; `[` and `]` change the radius. Clicks off the terrain still select
objects.

**Bake displacement** (Paint brush): the painted layer's height map shapes the ground as it is painted. White goes
up and black down by **Bake depth** (meters from black to white), and mid grey stays. The relief comes in as fast as
the paint and is measured from the heights when the stroke began, so it doesn't pile up while the button is held.
Where the layer was already painted, less is added (none where it was fully painted). The map lies as the shader shows
it on flat ground (x, z / tiling).

The relief goes into **detail patches** finer than the height grid (**Bake detail**: x4, x8 or x16 finer cells per
grid cell; x8 is about 10 cm on a 513 grid over 400 m), so rocks, cracks and tile joints stand out as real geometry
that casts shadows. A patch covers 32 x 32 grid cells and is made only where something is baked; it rides on the
grid, so sculpting afterwards moves it along. The map is averaged down to about half the patch spacing. A few spare
patch surfaces are kept, so baking into new ground needs no rebuild until they run out (then once, when the stroke
ends). Memory: about 5 MB a patch at x8, 20 MB at x16. They are saved in `<scene>.terrain-detail.bin`. Changing
Bake detail, the grid size or the resolution drops them (Subdivide keeps them). **Height grid** bakes into the grid
itself, as before.

**Subdivide** (Size section): twice the heights along each side at half the spacing (513 -> 1025 -> 2049 -> 4097), for
finer sculpting and baking. Old heights stay where they were. The new ones in between follow the curve of the ground
(cubic), so slopes stay smooth instead of turning into flat facets. Under baked detail the grid stays exactly as it was
and the detail patches are kept at half the Bake detail factor (the same spacing; x2 goes into the grid). Strokes made
before can't be undone after it. Each step has four times the triangles: 2 M at 1025, 8 M at 2049 and 34 M at 4097.
Built, a terrain takes about 160 bytes of GPU memory a triangle (1.3 GB at 2049, 5.4 GB at 4097), and half as much again
while it is built. A grid that would not fit in what the GPU has free (VK_EXT_memory_budget) is refused: Apply size and
Subdivide are greyed out with the reason below them, and the MCP `terrain` tool answers with an error. Built anyway, it
would run out of memory and lose the GPU (4097 x 4097 on an 8 GB GPU did).
**Apply size** with a larger resolution resamples bilinearly instead.

**Patches** (grid culling): **Split into patches** cuts the terrain's mesh into square patches (**Patch size**, e.g.
50 m: 8 x 8 on the default terrain), each its own object. The culling grid (Environment > Culling grid) can then leave
out those out of view, as it does models and trees. One mesh can only be kept or culled as a whole. If the culling grid
is off, splitting turns it on, fitted to the patches with a cell per patch and a ring round them; **Fit culling grid**
does that again. Best done once the terrain is ready, though sculpting, painting, baking and undo still work on patches
(only the patches a stroke touched are rebuilt when it ends). **One mesh** joins them again. The patches (and the
detail patches) share one material, so even 64 x 64 of them leave the scene's 4096 materials for everything else. The patch size is saved as
`"meshPatchCells"` (grid cells along a side) and keeps its size in meters through Subdivide and Apply size.
Patches beyond the culling grid's view distance are left out too, so set it to how far the ground must show.
`Scenes/terrain_patches_test.json` is the lakeside scene subdivided to 1025 and split into 64 patches. The MCP tool
`terrain` does the same (`subdivide`, `patch_cells`, `fit_culling_grid`).

**One patch at a time** (once split): **Select patch**, then click the terrain. The patch under the pointer is outlined
in white, the selected one in cyan. While a patch is selected, sculpting, painting and baking change only that patch.
**Refine** gives it a grid of its own 2, 4, 8 or 16 times finer than the rest. On a 0.78 m grid, x8 gives 10 cm
triangles where you need them, for finer sculpting and baked relief. Refining starts from the ground as it is,
including baked detail inside the patch, and clears the undo. x1 puts the patch back into the main grid, and the finer
shapes are lost. The window shows the triangles each step costs, and the GPU memory guard refuses a refinement that
would not fit. **Match edges (-x to +x, -z to +z)** makes the patches meet again after they were sculpted apart. It
works from -x to +x and from -z to +z. Each patch's edge takes the heights of the patch before it, at the coarser of
the two spacings, and the finer side follows in straight lines. Corners take the value of the patch furthest to -x and
-z. Refined patches are saved beside the scene as `<scene>.terrain-fine.bin`. Subdivide, Apply size and changing the
patch size put them back into the main grid first. Culling leaves out-of-view patches out of the picture, but every
patch still stays in GPU memory, so refined patches cost memory wherever the camera is. MCP: `terrain` with
`select_patch`, `refine`, `match_edges` and `stroke` (a brush stroke at a point).

**Displacement strength** (shown once something is baked): how much of the baked relief shows, 0 flat, 1 as baked,
3 three times as deep. The ground reshapes as the slider moves; the baked relief itself is kept, so it can be turned
back, and it is saved with the scene. Relief baked into the height grid is not scaled.

**Undo** (**Undo stroke** in the window, Ctrl+Z while the brush is on, Edit > Terrain Brush > Undo Stroke): sculpting,
painting and baking, one stroke at a time, the last first. Each stroke records the heights and blend texels it touched
as they were. Up to 32 strokes (or 256 MB) are kept; resizing, Reset flat, loading and a change in the number of blend
maps clear them.

**Layers**: every ground type in `Textures/terrain`, that is every folder there with an `albedo.png`, the engine's and
a project's own (`<project>/Textures/terrain/<type>/`) alike. Each of the
other maps (`normal.png`, `roughness.png`, `metallic.png`, `ao.png`, `displacement.png`, `emissive.png`) is used if the folder has it
and read as neutral if not: no normal map gives a flat surface, no roughness map roughness 1 (times the layer's
roughness), no metallic map not metallic, no ao map no occlusion, and no height map mid grey (flat, both for blending
with other layers and for baking). The layer's entry in the Terrain window lists the maps it goes without. Grass, rocky, badland and bumpy come first (as before),
the others follow by name; up to 32 layers (eight blend maps). To add a ground type, put a new folder there: scenes opened afterwards get
it as a layer painted nowhere yet, and **Rescan textures** adds it to the open one. **Add layer...** adds any texture
folder under `Textures` that has an `albedo.png`. Each layer has a texture set
(any such folder, or single files), a tiling in meters, a tint, a roughness factor and a normal strength; changes
apply at once, without rebuilding the scene. At each point the four strongest layers are blended.

**Glowing ground** (`emissive.png`, e.g. hell magma): the layer gives off its emissive map's colour times **Glow**
(in the layer's entry), blended with the other layers like its other maps. It also lights its surroundings: where a
glowing layer is painted, triangles over the ground (a little above its baked relief, facing up) are sampled as lights,
so nearby objects get clean light rather than noise. They follow the paint when a stroke ends; up to 8192 of them,
grid cells merged into larger blocks when more ground glows. The first glowing layer of a terrain rebuilds the
scene once (room for its lights). Scenes saved before pick up the `emissive.png` beside a layer's albedo.

How it looks right: the layer textures are not mapped with the mesh's texture coordinates but projected from the
position along the three axes (triplanar mapping, weighted by the surface normal), so steep slopes and cliffs keep
the texture's proportions instead of stretching it; normal maps are projected the same way ("whiteout" blend). Where
layers mix, each layer's height map decides which one shows (*blend softness*): rocks poke out between grass instead
of the two fading into each other. All of it is in `Shaders/terrain.slang`.

How editing stays fast: the terrain is one mesh whose vertices are rewritten in place (only the rows a dab touched),
its acceleration structure refitted every frame of a stroke and built anew when the button is released; only the
changed texels of the blend map are uploaded (`RayTracingScene::AddEditableSurface`, `UpdateSurfaceVertices`,
`UpdateTextureRegion`, recorded with the frame in `RecordEdits`).

Saved with the scene: the settings and layers in the scene file, the heights in `<scene>.terrain-heights.bin` (32 bit
floats) and the blend maps in `<scene>.terrain-blend.png` (RGBA = the weights of layers 1-4; it can be painted in any
image editor too), `<scene>.terrain-blend-2.png` (layers 5-8) and so on, one per four layers.

```json
"environment": { "terrain": true, ... },
"terrain": { "size": 400, "resolution": 513, "blendResolution": 1024, "position": [0, -3.73, 0], "blendSoftness": 0.15,
             "layers": [ { "name": "Grass", "albedo": "Textures/terrain/grasss/albedo.png", "tiling": 2.5, ... }, ... ],
             "heights": "Scenes/terrain.terrain-heights.bin", "blend": "Scenes/terrain.terrain-blend.png" }
```

### Terrain paths: roads, trails and riverbeds

A path is an entity with a **Terrain path** component (`terrainPath`): a Catmull-Rom spline through its points, `width`
metres across, blending into the ground over its `shoulder` on each side. It is laid into the terrain as one terrain
stroke: the ground near it moves towards the path's level (`flatten`: 1 is level across, a road; lower follows the
ground, a trail), sunk `depth` metres below the ground around it, with baked detail flattened under it, and a terrain
`layer` painted along it with soft (`edgeSoftness`) and ragged (`edgeNoise`) edges. Its level is the ground's, averaged
over `smoothing` metres along it, so it has fewer bumps and gentler grades than the ground. Grass and other clutter
limited to another layer thin out on it by themselves.

**Relief** (`displace`): a height map baked into the ground where the path is painted (mid grey stays, white up, black
down). The map is the layer's own height map, or any image (`displacementMap`). `displacementStrength` is metres from
black to white (negative inverts), and `displacementTiling` is metres per repeat. With `displacementAlongPath` the map
is laid along the path, u along it and v across it, so cobbles follow its turns; off, it is laid in world space. The
relief goes into the terrain's detail patches (about 10 cm with the default grid), which are made along the path where
there are none yet. Without detail patches it goes into the height grid, and over refined patches into their own grid.
Applying again replaces it, like the rest of the path.

**Window > Paths** (or **Edit > Paths**):

* **New path**, then with **Edit points in the view** on: a click on the terrain adds a point at the end, dragging a point
  moves it, Shift + click on the path puts one in between, Ctrl + click takes one away. The selected path shows on the
  ground: its centre line, its edges and its points.
* **Generate route**: the cheapest way over the terrain from each waypoint to the next (A* on a grid of the ground about
  the height grid's spacing, 16 directions). Distance costs, and so does steepness, both climbing and sidehills
  (`slopeCost`, against `maxSlope`; ground steeper than that is avoided unless there is no other way). `meander` adds
  wandering for natural trails. The route is smoothed and becomes the path's points, `pointSpacing` apart, every waypoint
  among them. The first time, the path's points become its waypoints (blue diamonds). After that, clicks place and move
  waypoints and the route follows them.
* **Apply to terrain**: levels and paints. Applied again, it replaces its last application, as long as the terrain was
  not edited in between. With **Apply as I edit** on, every change (points, settings) does that once the mouse is
  released. Ctrl+Z with the terrain brush on takes it back like any stroke. Applied in a later session, it lays on top of
  what is there.
* Presets: **Trail** (1.6 m, worn in, ragged, meandering, mud, 5 cm of relief), **Road** (5 m, level across, gentle
  grades, cobblestone, 10 cm of relief along the road), **Riverbed** (sunk 0.9 m, winding along the low ground, sand: put
  water in it).

For agents, the MCP tool `terrain_path` sets waypoints (or points), the layer by name, generates and applies. In
`Scenes/terrain_paths.json`, on hilly ground, a 496 m trail climbs 15.8° at its steepest where the straight line
climbs 54.5°, and a road with three waypoints keeps under 10.4°.

```json
"terrainPath": { "points": [[x, y, z], ...], "waypoints": [[-170, 2.1, 60], [0, -1.4, -150], [170, 0.5, -40]], "closed": false,
                 "width": 5, "shoulder": 4, "flatten": 1, "depth": 0, "smoothing": 24, "layer": 13, "paint": 1,
                 "edgeSoftness": 0.35, "edgeNoise": 0.1, "displace": true, "displacementMap": "", "displacementStrength": 0.1,
                 "displacementTiling": 2, "displacementAlongPath": true, "slopeCost": 14, "maxSlope": 12, "meander": 0.05, "pointSpacing": 10, "seed": 1 }
```

### Camera paths

A scene can hold camera paths: keys (where the camera is and what it looks at) joined by a centripetal Catmull-Rom
spline, which passes through every key without loops or overshoot where keys are unevenly spaced. The camera flies
the active path at a constant speed whatever the spacing of the keys (an arc length table maps distance to the
spline), speeding up from rest and slowing down to it over the *ease* time at the ends. A *loop* path joins its last
key to the first and goes round until stopped; *look along the path* turns the camera where the path goes instead
of where the keys look. The default scene has one, *Around the cabin*: press `P` to fly it.

| Input | Action |
| --- | --- |
| `P` | Fly the active path, or stop (from the start again once it has ended) |
| `K` (edit mode) | Add a key where the camera is and where it looks, after the selected key (makes a path if there is none) |

The **Camera** window (edit mode) sets the free flight speed and edits paths: new, remove, name, speed, ease, loop,
look along the path, play / stop, a time slider to scrub through the flight, and the keys (select, double click or
**Go to** to look from one, **Set to view**, reorder, remove, or type positions). The active path is drawn in the
view, with each key's number and where it looks. While a path plays, the mouse and `W` `A` `S` `D` `R` `F` do not move
the camera and the window title shows the time. Paths are saved in the scene file:

```json
"cameraPaths": [
  { "name": "Around the cabin", "speed": 6, "ease": 1.5, "loop": true, "lookAlongPath": false,
    "keys": [ { "position": [29, -2.6, 17], "target": [4, -0.6, -3] }, { "position": [12, -1.5, 30], "target": [12, -1.5, 4] } ] }
],
"activeCameraPath": 0
```

The code: `Scene/CameraManager` (paths, playback, free flight), `Editor/CameraEditor` (the window and the drawn path).

### Adding a denoiser

Derive from `Denoiser` (`Graphics/Vulkan/Raytracing/Denoiser.h`), implement `Resize` / `Denoise` / `GetOutputView`, and register the class in
`CreateDenoisers()` (`Denoiser.cpp`). The path tracer hands every denoiser the same G-buffer (`GBuffer.h`): noisy radiance, diffuse and
specular albedo, normal, roughness, depth, motion vectors and specular hit distance. `ComputePass` wraps a full-screen compute shader.

## 🎮 Controls

| Input | Action |
| --- | --- |
| Mouse | Look around |
| `W` `A` `S` `D` | Move |
| `R` / `F` | Move up / down |
| `N` | Next denoiser (DLSS Ray Reconstruction → SVGF → Accumulation) |
| `1` / `2` | Exposure down / up (1/3 stop; saved with the scene) |
| `3` / `4` | Fewer / more paths per pixel |
| `9` / `0` | Decrease / increase environment map intensity |
| `U` | Next upscaling mode (Native → Quality → Balanced → Performance → Ultra Performance). Chosen from the display size until pressed |
| `V` | Toggle vsync |
| `T` | Toggle fullscreen (exclusive, at the desktop resolution) |
| `P` | Fly the active camera path, or stop (see *Camera paths*) |
| `F5` | Play, or stop (the scene goes back as it was; see *Play mode*) |
| `F6` | Pause or resume game time (playing) |
| `F7` | Step one frame (playing; pauses) |
| `F8` | Free camera, or back to the game's camera (playing) |
| `Shift` + click (edit mode) | Send the selected agent there (see *Navigation*) |
| `Alt` + drag | Pull cloth (edit mode and play mode; a hard pull tears a tearable one) |
| `Alt` + `Shift` + drag | Cut cloth along the way the mouse goes |
| `E` | Edit mode: select, move, rotate and scale objects, the Scene, Trees and Camera windows (see *Editing the scene*, *Scene files*, *Camera paths*, *Tree editor*) |
| `Esc` | Quit |

The window title shows the active denoiser, the upscaling mode and render resolution, the paths per pixel, the frame rate
and the GPU time of each pass. Upscaling modes other than Native are DLSS's; the other denoisers are upscaled bilinearly.

---

## 🛠️ Road Map / Future Developments

Below is the active development checklist for the renderer.

### 💡 Rendering & Lighting

- [x] Multiple Importance Sampling (MIS) lighting
- [x] Refraction and Fresnel effects
- [ ] Caustics (light focused through glass)
- [x] Recursive BRDF evaluation / ray depth handling
- [x] Normal mapping
- [x] Displacement mapping
- [x] Denoiser integration (SVGF & DLSS Ray Reconstruction)

### ⛰️ Procedural & Special Effects
- [x] Terrain: sculpted and painted in the editor (triplanar, height blended layers)
- [ ] Procedural terrain generation
- [x] Procedural tree generation
- [x] Particle systems: Particle Editor, built-in effects, volumetric fire
- [ ] GPU-driven particle effects

### 🏗️ Scene Graph & Performance
- [ ] Acceleration structure (BLAS/TLAS) refitting
- [ ] Full hierarchical scene graph
- [x] Instance buffer updates for dynamic object movement (editor gizmos)
- [x] Scene configuration files using JSON (`Scenes/*.json`, saved and loaded from the File menu)

### 🏃 Animation & Physics
- [x] GPU skinning (procedural tree in the wind, angular springs)
- [ ] Skeletal animation support
- [x] Integration of a physics engine (Jolt Physics: rigid bodies, terrain, buoyancy in the simulated water)
- [x] Cloth: XPBD with self collision, wind, collisions, two way coupling with rigid bodies, tearing and cutting

### 🐛 Bug Fixes & Refinement
- [ ] Improved glTF binary format compliance (roughness, metallic parameter checks)

---