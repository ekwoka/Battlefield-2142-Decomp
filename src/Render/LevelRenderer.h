// Draws a loaded level: the primary terrain with its colormaps, and the
// static objects placed by the level scripts with their meshes.
//
// A stand-in for RendDX9's renderers (terrain and the surrounding terrain,
// static, bundled and skinned meshes with their LODs, roads, undergrowth,
// water, particles, decals), the dynamic shadows, the hemi maps, the sky's
// clouds and sun flare and the post-production: the original's shaders
// rewritten for the GPU layer, with frustum culling.
#pragma once

#include "Animation/Pose.h"
#include "AnimatedUV.h"
#include "Culling.h"
#include "DistanceFade.h"
#include "MeshLights.h"
#include "EnvMaps.h"
#include "Fog.h"
#include "TerrainLod.h"
#include "TickBlend.h"
#include "TitanParts.h"
#include "Terrain/Undergrowth.h"
#include "Effects/Effects.h"
#include "Scene/EffectSettings.h"
#include "GpuContext.h"
#include "OverheadView.h"
#include "PostProduction.h"
#include "SimpleShadowmap.h"
#include "Hud/Hud.h"
#include "UI/MenuDraw.h"
#include "World/WorldMath.h"

#include <array>
#include <functional>
#include <initializer_list>
#include <map>
#include <unordered_map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace dice::hfe {
namespace io {
class FileManager;
}
namespace world {
class Object;
class ObjectManager;
class ObjectTemplate;
class ObjectTemplateManager;
} // namespace world
namespace geom {
class GeometryTemplateManager;
}
namespace terrain {
class Heightmap;
class HeightmapCluster;
struct TerrainData;
class UndergrowthGenerator;
} // namespace terrain
namespace effects {
class EffectManager;
}
namespace scene {
struct HemiMapSettings;
struct LightSettings;
struct OvergrowthSettings;
struct ParticleSystemSettings;
struct QualitySettings;
struct EnhancedSettings;
struct WindSettings;
struct PostProductionSettings;
struct ShadowSettings;
struct RendererSettings;
struct SkySettings;
struct WaterSettings;
} // namespace scene
} // namespace dice::hfe

namespace dice::hfe::render {

namespace rt {
class RtGpu;
class RtHalfRes;
struct MeshCache;
struct DynamicMeshes;
struct View;
}

struct Camera {
	Vec3f position;
	float yaw = 0;   // radians, 0 looks along +z
	float pitch = 0; // radians, positive looks up
	float fovY = 1.0f;
	float nearPlane = 0.5f;
	float roll = 0; // radians about the view axis (a seat camera's shakes)

	Vec3f forward() const;
	Vec3f right() const;
	Mat4 view() const;
};

// A model of the first-person view (the held weapon, the soldier's arms):
// one geometry and LOD of a bundled or skinned mesh, placed in the world
// (BF2142.exe draws the first-person geometry, 0, of the soldier's and the
// weapon's meshes; the third person is geometry 1).
struct FirstPersonModel {
	std::string geometry; // the geometry template
	int geometryIndex = 0;
	int lod = 0;
	Mat4 world;
	// Skinned: the skeleton's node matrices in model space (as
	// LevelSources::skeletonPose gives them).
	std::vector<anim::Matrix> pose;
	// Bundled: the parts' transforms in model space (part 0 first).
	std::vector<Mat4> parts;
};

// The first-person pass, drawn over the world after a depth clear with its
// own projection (RendDX9's first-person pass), so the weapon never cuts
// into walls.
// A seat camera's static interior sun (BF2142.exe 0x006104d0..0x00610580,
// PlayerCamera::insideSun): in the vehicle's inside view the cockpit is lit
// by this sun and ambient instead of the level's, and the dynamic lights
// only with allowInsideDynamicLights.
struct InsideSun {
	bool dynamicLights = true;
	std::array<float, 3> direction {-0.25f, -0.5f, 0.75f}; // the way the light travels
	std::array<float, 3> color {1, 1, 1};
	std::array<float, 3> ambient {0.7f, 0.7f, 0.7f};
};

struct FirstPersonScene {
	// RendDX9's first-person view (+0xfc of the renderer): its own 0.82 rad
	// whatever the world's field of view or zoom, near
	// renderer.tweakNearPlane1p (0.16), far 15 (0x1002aba0).
	float fovY = 0.82f;
	float nearPlane = 0.16f;
	float farPlane = 15.0f;
	std::vector<FirstPersonModel> models;
	bool weaponZoomed = false;
	bool cloaked = false;
	// Effects of the first-person models (the muzzle flash), drawn in the
	// same pass; may be null.
	const effects::EffectManager* effects = nullptr;
	// The unsmoothed eye used to place these models and their effects.
	std::optional<Camera> placementCamera;
};

struct LevelSources {
	const io::FileManager& files;
	const world::ObjectTemplateManager& templates;
	const world::ObjectManager& objects;
	const geom::GeometryTemplateManager& geometries;
	const terrain::HeightmapCluster& heightmaps;
	const terrain::TerrainData* terrainData; // terraindata.raw header, if loaded
	const scene::LightSettings& lights;
	const scene::SkySettings& sky;
	const scene::WaterSettings& water;
	std::string levelPath; // "Levels/<name>/"
	// Animation played by skinned objects for previewing (a .baf path); empty for the setup pose.
	std::string previewAnimation;
	// The animation an object plays now (a .baf path), asked each frame;
	// empty keeps the preview animation.
	std::function<std::string(uint32_t object)> animationFor;
	// The authored AnimationManager.length of the selected clip (seconds);
	// zero uses the clip's native 24 fps duration.
	std::function<float(uint32_t object)> animationDurationFor;
	// The pose of an object's skeleton from the game's animation systems
	// (world matrices per node); false to play the preview animation.
	std::function<bool(uint32_t object, const anim::Skeleton& skeleton, std::vector<anim::Matrix>& world)> skeletonPose;
	// Object slot 0x8c: the collision-based radius including its children.
	// Zero means no physics body; use the render mesh's radius instead.
	std::function<float(uint32_t object)> objectRadius;
	// The same radius for an object of a template on its own (GameWorld::templateRadius).
	std::function<float(const world::ObjectTemplate&)> templateRadius;
	// All mesh-part transforms of an object (relative to it) when the game
	// places them itself (held weapons); false otherwise.
	std::function<bool(uint32_t object, std::vector<anim::Matrix>& parts)> partTransforms;
	// Parts the game moves (wheels, steering): an offset and yaw/pitch/roll
	// before the part's placement in its parent; asked each frame.
	std::function<bool(uint32_t object, const std::string& part, world::Vec3& offset, world::Vec3& rotation)> partPose;
	// False when partBone / partPose can only place the object's LookAtObject
	// and silo parts (GameWorld::posesParts); unset: ask for every part.
	std::function<bool(uint32_t object)> partsPosed;
	// A Titan part's look by its template's name: 0 whole, 1 wrecked (its wreck geometry), 2 gone (hidden).
	std::function<int(uint32_t object, const std::string& part)> partLook;
	// Ordinary vehicle armour's wreck look (including its delay/opt-out).
	std::function<bool(uint32_t object)> vehicleWreckLook;
	// The camera's ray to an object: an alpha_one glow's fade (MeshQueues.h
	// glowFadeStep, retail); enhanced.glowOcclusion (not retail) also skips a
	// depth-tested lamp halo while its source is hidden.
	std::function<bool(const Vec3f& eye, const Vec3f& source, uint32_t owner)> glowVisible;
	// Parts posed by the object's bundle skeleton (boneIndex): the part's
	// whole local matrix in its parent's frame, in place of its placement.
	std::function<bool(uint32_t object, const std::string& part, anim::Matrix& local)> partBone;
	// The HUD drawn over the frame (quads in its 800 x 600 screen), asked
	// each frame with the seconds since the last one.
	std::function<std::vector<hud::HudQuad>(float seconds)> overlay;
	// The console window's quads, drawn over everything else, HUD or not (RendDX9 0x1002cef0 draws it last
	// in the frame, 0x1002ba20, while MainConsole is open); empty while it is closed.
	std::function<void(std::vector<hud::HudQuad>& quads)> console;
	// Remaster's widescreen HUD fix (Shaders_client_hudfix.zip's PortedMenuShader.fx vsFFP): every HUD vertex's
	// x times fAspectComp (12/16) about the screen's centre, except its markers (hudfixMarkers); 1 without it.
	float hudXScale = 1.0f;
	// That shader is loaded: HUD vertices of alpha 0.01 are its markers, unscaled and opaque
	// (Render/HudBlend.h hudfixMarker). Not with enhanced.hudWidescreen's scale or the base game,
	// whose PortedMenuShader.fx passes every vertex colour through.
	bool hudfixMarkers = false;
	// A Flash menu over everything (the main menu, the end of round).
	std::function<ui::MenuFrame(float seconds)> menu;
	// Effects to draw (particles), if any.
	const effects::EffectManager* effects = nullptr;
	// More of them, drawn with those (the bundles attached to objects:
	// engines, exhausts, trails; effects::ObjectEffects).
	const effects::EffectManager* objectEffects = nullptr;
	// Templates drawn this frame without an object of their own: the
	// rounds in flight and lying (GameWorld's projectiles, whose objects
	// RendDX9 draws as any bundled mesh: the GenericProjectile's
	// ObjectTemplate.geometry at the round's matrix; client::RoundVisuals).
	// Their geometry's parts sit as the template's children place them.
	// Asked by syncObjects; may be null.
	struct PlacedTemplate {
		const world::ObjectTemplate* objectTemplate = nullptr;
		effects::Vec3 position;
		effects::Mat3 rotation; // rows x, y, z
		uint32_t key = 0;       // a round's serial: drawn between its last two ticks (0: as given)
		int geometryIndex = -1; // the mesh's geometry (-1: the exterior)
	};
	std::function<void(std::vector<PlacedTemplate>& out)> placedTemplates;
	// Filled by syncObjects: the moving objects' drawn positions this frame
	// (between their last two ticks), for what is projected over them.
	std::unordered_map<uint32_t, std::array<float, 3>>* drawnPositions = nullptr;
	// The first-person view, asked each frame: false draws none.
	std::function<bool(FirstPersonScene& scene)> firstPerson;
	// Objects the world pass leaves out this frame (in first person the
	// player's own soldier, its weapon and kit); asked by syncObjects.
	std::function<bool(uint32_t object)> hiddenInView;
	// The geometry and LOD an object's meshes with more than one geometry
	// draw instead of the exterior (a vehicle's cockpit seen from inside,
	// BF2142.exe 0x00612880); false for the default. Asked by syncObjects,
	// with playerView false when the commander camera owns the world view.
	std::function<bool(uint32_t object, const std::string& source, bool playerView, int& geometry, int& lod)> geometryFor;
	// The vehicle the view is inside (its cockpit drawn), 0 for none.
	std::function<uint32_t()> cockpitVehicle;
	// Rain and snow (rainManager.*), if any.
	const scene::RainSettings* rain = nullptr;
	// renderer.global*LodDistanceScale and terrainCuller.* (defaults if null).
	const scene::RendererSettings* renderer = nullptr;
	// Told how far build() got (0..1, the last call 1), for a loading screen.
	std::function<void(float done)> buildProgress;
	// renderer.bloom*/default*/emp*, shadowManager.*, HemiMapManager.*
	// (defaults if null).
	const scene::PostProductionSettings* post = nullptr;
	const scene::ShadowSettings* shadows = nullptr;
	const scene::HemiMapSettings* hemi = nullptr;
	// ParticleSystemManager.*, windManager.*, VideoSettings.* (defaults if null).
	const scene::ParticleSystemSettings* particles = nullptr;
	const scene::WindSettings* wind = nullptr;
	const scene::QualitySettings* quality = nullptr;
	// The collision faces (the projectile LOD's) of `object` within `radius`
	// of `center`, for a decal's clipping (RendDX9 0x10165f60 / 0x101655c0):
	// object 0 the static objects' in world space, only those of `owner`
	// when it isn't 0; else that moving object's in its own space, or its
	// collisionPart `part`'s (Decal::part, not -1) in the part's. None if
	// null.
	std::function<void(uint32_t object, uint32_t owner, int part, const effects::Vec3& center, float radius,
		std::vector<std::array<effects::Vec3, 3>>& faces)>
		collisionFaces;
	// A moving object's collisionPart `part` (Decal::part): its frame in the
	// object's now (rows x, y, z); false without one.
	std::function<bool(uint32_t object, int part, effects::Mat3& rotation, effects::Vec3& position)> collisionPartFrame;
	// Overgrowth.* as the level's Overgrowth.con set them (else the file is read).
	const scene::OvergrowthSettings* overgrowth = nullptr;
	// The interior sun of the seat camera now; false when there is none.
	std::function<bool(InsideSun& sun)> insideSun;
	// The game state the post-production follows (EMP, tinnitus, the Titan
	// flash, the camera effect), asked each frame; none if null.
	std::function<void(PostEffects& effects)> postEffects;
	// The team's Titan (1 PAC, 2 EU; 0 without one), for the Titan
	// interiors' hemi maps (HemiMapManager.loadTitanHemiMap).
	std::function<uint32_t(int team)> titanObject;
	// Hidden objects drawn as active camouflage (a cloaked soldier's
	// refraction); asked each frame for the hidden ones.
	std::function<bool(uint32_t object)> cloaked;
	// The commander's overhead view, asked each frame: true while it is
	// on (the world pass is then drawn from it, without the first person).
	std::function<bool(OverheadView& view)> overheadView;
	// Told each frame whether the camera is inside a Titan (the object
	// drawer's slot 0x40, which RendDX9's NametagManager reads too,
	// 0x100f3490: the 3D icons' showInside / showOutside); may be null.
	bool* cameraInTitanOut = nullptr;
	// Whether the camera is in a Titan, as the exe decides it
	// (GameWorld::cameraTitan, 0x006fa8b0); null: within a room's box.
	std::function<bool(const Vec3f& camera)> cameraInTitan;
	// GameLogic.maximumLevelViewDistance (GSViewDistance): the view
	// distance the objects' distance fade cuts at (DistanceFade.h); null:
	// 500, the unset GSViewDistance BF2142.exe 0x00434610 reads.
	std::function<float()> viewDistance;
	// The active view position and scaled far distance, including overhead.
	std::function<void(const Vec3f& position, float farDistance)> impactView;
	// enhanced.* (Scene/EnhancedSettings.h): the render passes that aren't
	// retail (Enhanced/LevelRendererEnhanced.cpp); null or off: none.
	const scene::EnhancedSettings* enhanced = nullptr;
};

struct LevelStats {
	size_t meshes = 0;
	size_t missingMeshes = 0;
	std::vector<std::string> missingMeshNames; // geometry: reason
	size_t textures = 0;
	size_t missingTextures = 0;
	size_t instances = 0;
	size_t terrainPatches = 0;
	bool terrainLods = false; // the primary terrain drawn from terraindata.raw's LOD meshes
	size_t lightmappedInstances = 0;
	size_t roads = 0;
	size_t undergrowthTypes = 0;
	size_t missingRoads = 0;
	size_t surroundingPatches = 0;
	bool hemiMap = false;     // a base hemi map loaded
	size_t cloudLayers = 0;   // the sky's cloud layers drawn
	bool sunFlare = false;    // a sun flare drawn
	size_t normalMapped = 0;  // bundled and skinned materials drawn with their normal maps
};

class LevelRenderer {
public:
	explicit LevelRenderer(GpuContext& gpu);
	~LevelRenderer();

	void build(const LevelSources& sources);
	const LevelStats& stats() const { return m_stats; }
	// enhanced.rtao: what its BVH and buffers take on the GPU now (0 while it is off).
	uint64_t rtaoBytes() const;
	// enhanced.rtaoMotion: whether the last frame's RTAO history followed the motion vectors.
	bool rtaoByMotion() const;
	// enhanced.rtaoDynamic: last frame's moving objects in RTAO's scene.
	struct RtaoDynamicStats {
		bool on = false;          // the scene has their room
		uint32_t placed = 0;      // BLAS instances (a vehicle's parts each) in their tree
		uint32_t leftOut = 0;     // past the room, or their geometry not in the scene yet
		uint32_t geometries = 0;  // moving geometries read (every LOD, by part)
		bool rebuilt = false;     // their tree built afresh (else refitted)
		double cpuMs = 0;         // placing them and updating the tree
		uint32_t uploadBytes = 0; // their tree's nodes and instances, uploaded
		// enhanced.rtaoSkinned: the drawn soldiers (skinned meshes) in it,
		// those past the deformable room or whose BLAS couldn't be written,
		// the models (meshes by LOD) read, their triangles, and the palettes
		// and jobs uploaded (no triangles: rt_skin.comp skins them).
		bool skinnedOn = false;
		uint32_t skinnedPlaced = 0, skinnedLeftOut = 0, skinnedModels = 0, skinnedTriangles = 0;
		uint32_t skinnedUploadBytes = 0;
	};
	RtaoDynamicStats rtaoDynamic() const { return m_enh.rtDynamicStats; }

	// A camera position above the middle of the placed objects.
	Camera suggestedCamera() const;

	// The overhead view's camera (OverheadView).
	Camera overheadCamera(const OverheadView& view) const;

	// Follows the world's objects: moves instances with their objects, adds
	// new objects and drops removed ones (call once a frame before draw).
	// Objects are drawn between their last two ticks' transforms (TickBlend.h).
	void syncObjects(TickBlend blend = {});
	// The effects' debris pieces (effects::DebrisPiece) as instances of their
	// mesh with only their geometryPart shown, replaced each frame.
	void syncDebris(const TickBlend& blend);
	// The placed templates (LevelSources::placedTemplates) as instances of
	// their geometry, replaced each frame; a keyed one (a round) between its
	// last two ticks, as retail draws its object (0x0043ef30).
	void syncPlaced(const TickBlend& blend);

	// Records a render pass into `commands` that clears and draws into
	// `color` (a swapchain or offscreen texture) using `target`'s depth.
	void draw(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* color, GpuContext::Target& target,
		const Camera& camera, const scene::LightSettings& lights);

private:
	struct IndexRange {
		uint32_t firstIndex = 0;
		uint32_t indexCount = 0;
	};
	struct Submesh {
		uint32_t firstIndex;
		uint32_t indexCount;
		int32_t vertexOffset;
		SDL_GPUTexture* texture;
		float alphaReference;
		int rig = -1; // skinned meshes: the bone set this material uses
		std::vector<IndexRange> particleSlots {}; // indices per pre-batched particle slot
		SDL_GPUTexture* detail = nullptr; // static mesh layers, null if unused
		SDL_GPUTexture* dirt = nullptr;
		SDL_GPUTexture* crack = nullptr;
		// Alpha mode 1: drawn after the opaque ones, sorted back to front
		// (RendDX9's transparency queues), or added when the geometry has
		// additive alpha (RSMTAdditive; 0x100c3880).
		bool blended = false;
		bool additive = false;
		int alphaMode = 0; // the material's: 0 opaque, 1 blended, 2 alpha tested (RendDX9's +0x15c)
		bool skadiReticle = false;
		bool glow = false; // an "alpha_one" technique: BMadditive's defaultTechnique (MeshQueues.h glowFadeStep)
		float uvScroll[2] = {0, 0}; // alpha mode 1: simpleUVTranslation, per second
		// Where the texture lies in an atlas (the overgrowth's distant trees'
		// textures, OvergrowthAtlas.tai): scale, then offset.
		float uvAtlas[4] = {1, 1, 0, 0};
		// mesh.frag's specular kind (LightingUniforms::eye.w): 1 / 2 a static
		// mesh's (StaticMesh.fx: the detail map's alpha as the gloss when it
		// has one and isn't alpha-tested, RaShaderSTM getCompositeDiffuse),
		// 3 / 4 a bundled mesh's (BundledMesh.fx: the colour map's alpha with
		// a "ColormapGloss" technique), 5 a skinned mesh's (RaShaderSM:
		// pow(N.H, SpecularPower 20) x the normal map's alpha, else
		// StaticGloss); 0 none (additive).
		int specularKind = 0;
		// StaticGloss (BundledMesh.fx): GeometryTemplate.setSpecularStaticGloss
		// for this geometry, LOD and material, else 0.15 (the material
		// block's, 0x10040070 +0xe0).
		float staticGloss = 0.15f;
		// A bundled or skinned mesh's normal map (RaShaderBM/SM
		// _HASNORMALMAP_) and its space: 1 the tangent's, 2 the object's
		// (RaShaderSM _OBJSPACENORMALMAP_); 0 none.
		SDL_GPUTexture* normalMap = nullptr;
		SDL_GPUTexture* giMap = nullptr; // bundled GI/burn mask, RGB multiplies base colour and specular
		int normalKind = 0;
		// A static mesh's RaShaderSTM per-pixel maps: the detail normal map
		// ("_deb", NDetail; its alpha the parallax height), the crack normal
		// map ("_crb", NCrack), and ParallaxScaleBias's scale (0: none).
		SDL_GPUTexture* detailNormal = nullptr;
		SDL_GPUTexture* crackNormal = nullptr;
		float parallax[2] = {0, 0};
		// Lit with the level's envmap (EnvMapManager.h).
		bool envMap = false;
		// A tree's leaves (a static mesh under "vegitation", RendDX9
		// 0x100de6d0; its leaf materials, treeLeaf / 0x100db6f0):
		// RaShaderLeaf's sway, alpha test and two sides.
		bool leaf = false;
		bool trunk = false;
		// A tree's leaves whose plain texture was kept for alpha to coverage
		// (0x10151830 skips the "_alphatest" one while antialiasing with
		// Alpha2Mask): its alpha runs 0..0.5 and RaShaderLeaf doubles it.
		bool coverageTexture = false;
		// A bundled material with an "AnimatedUV..." technique (RaShaderBM
		// _HASUVANIMATION_): its coordinates go through the instance's UV
		// matrices (AnimatedUV.h).
		bool animatedUV = false;
		// A bundled material whose technique names "NoHemiLight": no hemi map (RaShaderBM
		// _USEHEMIMAP_ off), the sky colour's ambient instead.
		bool noHemi = false;
	};
	struct RigBone {
		int node;
		anim::Matrix meshToBone;
	};
	struct GpuMesh {
		bool bundled = false;
		bool skinned = false;
		bool glow = false; // a submesh is an alpha_one glow
		// A skinned mesh's radius for the objects' distance fade
		// (boxHalfDiagonal of the LOD's box); bounds stay unknown for one.
		float skinnedRadius = 0;
		bool tree = false; // a static mesh under "vegitation" (+0x2a2; renderer.drawTrees)
		// A static mesh under "objects/water/" (the template's +0x2a8, set by
		// its load 0x100de6d0): it keeps its lightmap at the low lighting
		// quality (staticKeepsLightmap).
		bool waterObject = false;
		// A static mesh under "objects/roads/" (+0x2a0): drawn as a road
		// (RoadStatics.h), with RoadDetailNoBlend where its path also has
		// "noBlend" (+0x2a1).
		bool road = false;
		bool roadNoBlend = false;
		bool radiusShadowBounds = false; // GeometryTemplate.useRadiusForShadowDepth / Spatial
		// GeometryTemplate.isTitanInterior / isTitanExterior /
		// titanExteriorPartIndex (TitanParts.h) and the LOD's box (mesh
		// space; the interiors' rooms tell whether the camera is inside).
		bool titanInterior = false;
		bool titanExterior = false;
		int titanPart = 0;
		Vec3f boxMin, boxMax;
		size_t geometries = 1; // in its file
		size_t lodCount = 1;   // of the geometry drawn
		std::vector<float> lodDistances; // how far each LOD is drawn (empty: the defaults)
		// The exterior's first LODs dropped (GeometryTemplate.maxSkip3pLods
		// capped by the geometry quality's renderer +0x910): its LOD 0 drawn
		// from LOD skippedLods on.
		int skippedLods = 0;
		// The vertices' spheres by part (bundled meshes; one, part 0, for
		// static ones), in the part's space; unknown for skinned meshes.
		std::vector<BoundingSphere> partBounds;
		BoundingSphere bounds; // all of them, unmoved
		std::vector<std::vector<RigBone>> rigs;
		SDL_GPUBuffer* vertices = nullptr;
		SDL_GPUBuffer* indices = nullptr;
		uint32_t particleSlotCount = 0;
		std::vector<Submesh> submeshes;
	};
	struct Instance {
		const GpuMesh* mesh;
		Mat4 world;
		uint32_t object = 0; // the world object it belongs to
		Mat4 local;          // relative to that object
		SDL_GPUTexture* lightmap; // null without one
		float lightmapTransform[4];
		std::vector<Mat4> parts; // bundled meshes: part transforms relative to the object
		std::shared_ptr<anim::Skeleton> skeleton; // skinned meshes
		std::shared_ptr<anim::Animation> animation;
		float animationDuration = 0; // authored clip length, seconds; zero is 24 fps
		bool hidden = false; // its object is hidden
		bool occlusionGlow = false; // additive halo belonging to a supportsGlow light
		float glowFade = 0;     // its alpha_one glows' line-of-sight fade (glowFadeStep)
		uint32_t glowFrame = 0; // the last frame they were drawn (m_glowFrame)
		bool wornKit = false; // posed only by its wearer's skeleton (a kit has none of its own)
		float fade = 1;      // its object's fade (below 1: drawn blended, after the opaque ones)
		// The object manager's distance fade (DistanceFade.h: the render
		// object's +0x2c), its object's origin, its cull radius (the object's
		// radius x cullRadiusScale; below 0 not yet read) and whether its
		// template is a Soldier or PlayerControlObject (+0x144's scale).
		float distanceFade = 1;
		Vec3f objectOrigin {};
		float cullRadius = -1;
		bool cullActor = false;
		bool cullChild = false; // a child object under 0.8 x its group's radius (0x006fb280's second record)
		const world::ObjectTemplate* partsTemplate = nullptr; // whose children place the parts
		std::string source; // the child template it was made from (empty for the object's own)
		// A child under a RotationalBundle (a Titan gun's wreck HUD on its
		// barrel): the children's indices from the root's template down, to
		// place it each sync where its ancestors' poses put it (posedLocal).
		const world::ObjectTemplate* posedRoot = nullptr;
		std::vector<uint16_t> posedPath;
		std::string geometry;  // its geometry template
		int shownGeometry = -1; // the geometry drawn (-1: the exterior)
		int shownLod = 0;
		const GpuMesh* shadowMesh = nullptr; // cast instead of the shown geometry (null: the shown)
		// The exterior's LODs by distance, loaded when first drawn: the mesh
		// and that LOD's lightmap (the atlas keys name the LOD).
		struct Lod {
			bool resolved = false;
			const GpuMesh* mesh = nullptr;
			SDL_GPUTexture* lightmap = nullptr;
			float lightmapTransform[4] {1, 1, 0, 0};
		};
		std::vector<Lod> lods;
		// HemiMapConstantColor from a Titan interior's map (the exe's per
		// object cache, BM +0x2d0 / SM +0x570: kept while the object is
		// outside every map; 0.5 0.5 0.5 at first).
		mutable float titanHemi[3] = {0.5f, 0.5f, 0.5f};
		// Drawn into the dynamic shadow map this frame (the bundled
		// meshes' flag 0x80: object slot 0xb0 against the device's frame).
		mutable bool shadowCaster = false;
		bool overgrowth = false; // Object.isOvergrowth
		Lod overgrowthLod;       // its "<geometry>_lod" mesh
		// Its type's factor (+0x9c, OvergrowthBlend::typeFactor), its cell's
		// corner (x, the ground at the centre, z: OvergrowthLod.h) and its
		// lodTimer state (+0x5c).
		float overgrowthTypeFactor = 1;
		float overgrowthCell[3] {};
		mutable float overgrowthLodState = 0;
		bool debris = false;     // an effects' debris piece, placed afresh each frame (syncDebris)
		bool placed = false;     // a placed template (a round's mesh), placed afresh each frame (syncPlaced)
		// The mesh instance's UV matrices (RendDX9 +0x28c) and its parts'
		// animated-UV states (BF2142.exe's SimpleObject +0x160), in the
		// order collectParts meets them (AnimatedUV.h).
		std::array<UVMatrix, kAnimatedUVMatrices> uvMatrices {};
		std::vector<AnimatedUVState> uvStates;
		bool animatedUV = false; // a part has animatedUVTranslation or animatedUVRotation
		// The enhanced mode's motion vectors: where it was drawn last frame
		// (its world, parts and a skinned mesh's pose), and that frame's number.
		mutable Mat4 previousWorld;
		mutable std::vector<Mat4> previousParts;
		mutable std::vector<anim::Matrix> previousPose;
		mutable unsigned previousFrame = ~0u;
		std::vector<Mat4> partsTicked, partsPrevious; // the parts at the last two ticks (TickBlend.h)
		std::vector<uint8_t> partsBlended; // which of them retail blends (blendsBetweenTicks), by part
		std::vector<int> partsParent;      // the nearest part above each (-1: the object)
		// Each template child's local matrix (in its parent) at the last two
		// ticks, in the order collectParts walks them.
		std::vector<Mat4> nodesTicked, nodesPrevious;
	};
	// The children's blend while collectParts walks them (0x0043ef30).
	struct NodeTickBlend {
		Instance& instance;
		TickBlend blend;
		size_t next = 0;
	};
	// What the world pass draws of an instance this frame.
	struct DrawItem {
		const Instance* instance;
		const GpuMesh* mesh;
		SDL_GPUTexture* lightmap;
		const float* lightmapTransform;
		// A bundled mesh drawn by the Titan interior path (0x100c3880): its
		// envmap materials take the indoor cube.
		bool interior = false;
		// Its own fade this frame (the overgrowth's distance fade), else
		// below 0: the instance's.
		float fade = -1;
		float drawnFade() const { return fade >= 0 ? fade : instance->fade; }
	};
	std::vector<DrawItem> m_drawList;
	std::vector<const Instance*> m_roadStatics; // this frame's road static meshes in view (RoadStatics.h)
	size_t m_culledInstances = 0;
	// Culls the instances against the camera and picks their LODs.
	void prepareInstances(const Camera& camera, const Mat4& viewProjection);
	BoundingSphere instanceBounds(const Instance& instance, const GpuMesh& mesh) const;
	void lightmapFor(const LevelSources& sources, const std::string& geometry, int lod, const Mat4& world,
		SDL_GPUTexture*& lightmap, float transform[4]);
	struct TerrainPatch {
		Vec3f boundsMin, boundsMax;
		SDL_GPUBuffer* vertices = nullptr; // full detail; terraindata.raw's compiled vertices with m_terrainCells
		SDL_GPUTexture* colormap = nullptr;
		SDL_GPUTexture* lightmap = nullptr;
		SDL_GPUTexture* detailWeights[2] = {}; // layers 0-2 and 3-5
	};
	// A compiled road, drawn over the terrain patches its bounds overlap.
	struct Road {
		SDL_GPUBuffer* vertices = nullptr;
		SDL_GPUBuffer* indices = nullptr;
		uint32_t indexCount = 0;
		Mat4 world;
		SDL_GPUTexture* texture0 = nullptr;
		SDL_GPUTexture* texture1 = nullptr;
		RoadUniforms uniforms {};
		uint32_t priority = 0;
		float boundsMin[2] {}; // world x, z
		float boundsMax[2] {};
		// The compiled file's header sphere (world): the road renderer's
		// distance cull (0x100ba1d0, the road's +0x50 / +0x5c).
		Vec3f center;
		float radius = 0;
	};
	struct RoadLook {
		bool loaded = false;
		SDL_GPUTexture* texture0 = nullptr;
		SDL_GPUTexture* texture1 = nullptr;
		RoadUniforms uniforms {};
		uint32_t priority = 0;
	};
	static constexpr int kMaxDetailLayers = 6;
	// Where a texture lives in a texture atlas (.tai files).
	struct AtlasEntry {
		std::string atlas;
		float offset[2];
		float size[2];
	};

	// A geometry of a mesh file at a LOD; geometryIndex -1 is the one the
	// world shows (the exterior: 1 of bundled and skinned meshes with more
	// than one). overgrowth: a "<geometry>_lod" mesh as the overgrowth draws
	// it (overgrowthMaterial), cached apart from the same geometry placed alone.
	const GpuMesh* mesh(const LevelSources& sources, const std::string& geometryName, int geometryIndex = -1,
		int lod = 0, bool overgrowth = false);
	// A texture by path, its top mip levels skipped by its class at the
	// texture quality (RendDX9's texture classes, scene::TextureClass).
	SDL_GPUTexture* texture(const io::FileManager& files, const std::string& path,
		scene::TextureClass textureClass = scene::TextureClass::Default);
	void addTemplate(const LevelSources& sources, const world::ObjectTemplate& objectTemplate, const Mat4& local,
		const Mat4& objectWorld, uint32_t object, int depth, const std::string& path = {},
		const std::string& inheritedSkeleton = {});
	void addObject(const LevelSources& sources, const world::Object& object);
	void preloadKits(const LevelSources& sources);
	// A posed child's placement relative to its object: each level's child
	// placement, then its part's pose or bone (as collectParts places parts).
	Mat4 posedLocal(const world::ObjectTemplate& root, const std::vector<uint16_t>& path, uint32_t object) const;
	std::vector<uint16_t> m_buildChildPath; // addTemplate's children's indices down to the current one
	const world::ObjectTemplate* m_buildRoot = nullptr;
	// A part that animates its texture coordinates, placed relative to its object.
	struct AnimatedUVPart {
		const AnimatedUVSettings* settings;
		Mat4 local;
	};
	void collectParts(const LevelSources& sources, const world::ObjectTemplate& objectTemplate, const Mat4& relative,
		std::vector<Mat4>& parts, int depth, uint32_t object = 0,
		std::vector<AnimatedUVPart>* animated = nullptr, NodeTickBlend* tick = nullptr, bool posed = true) const;
	// A template's animatedUV* and Spring rotateUV values, read once.
	struct AnimatedUVLook {
		AnimatedUVSettings settings;
		bool rotateUV = false; // Spring +0x2b8: the wheel's mesh doesn't turn
	};
	const AnimatedUVLook& animatedUVLook(const world::ObjectTemplate& objectTemplate) const;
	mutable std::unordered_map<const world::ObjectTemplate*, AnimatedUVLook> m_animatedUVLooks;
	// What collectParts reads of a template's child that the template alone
	// decides, resolved on first use (retail keeps parts as linked child
	// objects, 0x0043ef30, and looks nothing up by name each frame).
	struct PartChild { // one per objectTemplate.children() entry, in order
		const world::ObjectTemplate* resolved; // null: not found then, looked up again each walk
		std::string poseName;                  // for LevelSources::partPose
		Mat4 node;                             // its placement in its parent
		int part = -1;                         // geometryPart, -1 if none in range
		bool blends = false;                   // blendsBetweenTicks
		bool keepsTurn = false;                // a Spring with rotateUV: the set rotation skipped
		bool asksAnyway = false;               // a LookAtObject or a silo's base or barrel (posesParts)
		const AnimatedUVLook* look = nullptr;  // only when it animates its UVs
	};
	const std::vector<PartChild>& partChildren(const LevelSources& sources, const world::ObjectTemplate& objectTemplate) const;
	mutable std::unordered_map<const world::ObjectTemplate*, std::vector<PartChild>> m_partChildren;
	std::vector<AnimatedUVPart> m_animatedUVParts; // syncObjects' scratch
	// Each object's transform at the last two ticks and as drawn (TickBlend.h).
	using ObjectBlend = render::ObjectBlend;
	std::unordered_map<uint32_t, ObjectBlend> m_objectBlend;
	std::unordered_map<uint32_t, ObjectBlend> m_placedBlend; // by PlacedTemplate::key
	std::map<std::pair<uint32_t, int>, ObjectBlend> m_decalPartBlend; // collision parts holding decals, by (object, part)
	Mat4 drawnTransform(const world::Object& object) const;
	// syncPlaced's: the templates asked for this frame, and each template's
	// parts at rest (collectParts without an object).
	std::vector<LevelSources::PlacedTemplate> m_placedScratch;
	std::vector<uint8_t> m_partsDoneScratch; // syncObjects' blendParts, per instance
	std::map<const world::ObjectTemplate*, std::vector<Mat4>> m_placedParts;
	bool m_hadPlaced = false;
	void buildTerrain(const LevelSources& sources);
	// The primary terrain's LODs (terraindata.raw's compiled patches, drawn
	// as RendDX9's terrain culler draws them: cells of terrainCuller.
	// baseCellSize metres, each at LOD 0..2 by its distance, its edges
	// stitched to finer neighbours, geomorphed in the vertex shader).
	struct TerrainNodeRange {
		uint32_t start = 0;
		uint32_t count = 0;
	};
	bool buildTerrainLods(const LevelSources& sources, int quads);
	// This frame's cells: visibility, LODs, stitches (0x1009f210, 0x1009cfa0).
	void updateTerrainCells(const Camera& camera, const Frustum& frustum);
	std::vector<TerrainLodCell> m_terrainCells; // row-major from the -x/-z corner (TerrainLod.h)
	std::vector<int> m_terrainCellNodes;        // each cell's node of the shared LOD index tree
	std::vector<std::array<TerrainNodeRange, 33>> m_terrainNodeRanges; // [node][lod * 11 + mask]
	int m_terrainCellsPerSide = 0;
	int m_terrainCellsPerPatch = 0; // per side
	float m_terrainLodSwitch = 0;   // this frame's LOD 0 distance (the culler's +0)
	float m_terrainHeightAboveGround = 0; // the camera's (terrain +0x294)
	CullMinimum m_cullMinimum; // the object fade's minimum (renderer +0x6b0; DistanceFade.h)
	float viewZoom(const Camera& camera) const;
	// The secondary heightmaps around the level (the surrounding terrain).
	void buildSurroundingTerrain(const LevelSources& sources);
	SDL_GPUTexture* cubeTexture(const io::FileManager& files, const std::string& path);
	void buildSky(const LevelSources& sources);
	void buildWater(const LevelSources& sources);
	void loadEnvMaps(const LevelSources& sources);
	void buildRoads(const LevelSources& sources);
	void buildUndergrowth(const LevelSources& sources);
	// Generates the undergrowth patches in view and drops distant ones.
	void updateUndergrowth(const Camera& camera);
	void drawUndergrowth(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const Camera& camera, const scene::LightSettings& lights);
	std::shared_ptr<anim::Skeleton> skeleton(const io::FileManager& files, const std::string& path);
	std::shared_ptr<anim::Animation> animation(const io::FileManager& files, const std::string& path);
	void loadLightmapAtlas(const LevelSources& sources);
	// The overgrowth's settings (Overgrowth.con) and texture atlases
	// (OvergrowthAtlas.tai, OvergrowthAtlas_alphatest.tai).
	void loadOvergrowth(const LevelSources& sources);
	std::map<std::string, AtlasEntry> m_overgrowthAtlas;          // by texture path (lower case)
	std::map<std::string, AtlasEntry> m_overgrowthAlphaTestAtlas; // the alpha-tested ones
	float m_overgrowthCloseDistance = 0; // the distant mesh from here (0: no overgrowth)
	// Overgrowth.viewDistance x closeDistPercentage, and viewDistanceScale
	// (+0x110) as Overgrowth.con set it and as the geometry quality's
	// switch would (0x10010040: 0.4 / 0.7 / 1) when the quality was loaded.
	float m_overgrowthCloseBase = 0;
	// Overgrowth.viewDistance (+0x24, 500 at 0x1008f3b0): the base cell
	// update (0x10120ef0) keeps a cell only while its nearest corner is
	// nearer than it, fading it over the last 30% (+0x20, 0.3); no zoom or
	// scale. The rewrite measures to each tree.
	float m_overgrowthViewDistance = 0;
	float m_overgrowthScriptScale = 1;
	float m_overgrowthQualityScale = 1;
	float m_overgrowthCloseDistFade = 0.3f; // +0xcc
	float m_overgrowthLodTimer = 0;         // +0x114
	float m_overgrowthCellSize = 125;       // the cells' side (OvergrowthCells::cellSize)
	uint64_t m_lastOvergrowthTicks = 0;     // lodTimer's clock
	uint32_t m_glowFrame = 0;               // prepareInstances' count (Instance::glowFrame)
	uint64_t m_lastGlowTicks = 0;           // the glow fade's clock (glowFadeStep)
	// The objects' distance fade this frame (DistanceFade.h): off for the
	// commander's overhead view, whose camera sits hundreds of metres up.
	// A deviation: the walk's filter flag 0x1000000 that skips the fade is
	// set only by the AI's queries (BF2142.exe 0x0089b860, slot 1
	// 0x00897af0); RendDX9's scene filters pass 2 (0x101aa0a0), so the
	// original's overhead view fades by its own camera.
	bool m_distanceFadeOn = true;
	bool m_playerObjectView = true;
	// This frame's VideoSettings view distance scale (frameViewDistanceScale:
	// 1 under the overhead view).
	float m_viewDistanceScale = 1;
	// This frame's close distance: the script's scale, or the quality's
	// once the video settings change it after the level's script ran (the
	// switch writes +0x110 when they are applied).
	float overgrowthCloseDistance() const;

	// The skinned instances' bone poses this frame (shared by the shadow
	// and world passes), and a submesh's palette into `transforms`.
	std::map<const Instance*, std::vector<anim::Matrix>> m_poses;
	const std::vector<anim::Matrix>& poseFor(const Instance& instance, float seconds);
	static void skinPalette(const GpuMesh& mesh, const Submesh& submesh, const std::vector<anim::Matrix>& pose,
		TransformUniforms& transforms);

	// The dynamic shadows (LevelRendererPost.cpp): an orthographic map
	// along the sun over a region ahead of the camera, its centre snapped
	// so the projection holds still between moves; the dynamic objects
	// redrawn into one map each frame, the static meshes into another only
	// when the region moves.
	struct ShadowRegion {
		bool enabled = false;
		Vec3f center;
		float radius = 0;      // half the region's side, metres
		float depth = 0;       // the light's depth range
		Mat4 viewProjection;   // world -> the light's clip space
		uint32_t size = 0;     // texels across
	};
	ShadowRegion m_shadow;
	SDL_GPUTexture* m_shadowDynamic = nullptr;
	SDL_GPUTexture* m_shadowStatic = nullptr;
	uint32_t m_shadowMapSize = 0;
	bool m_shadowStaticValid = false;
	bool m_shadowDrawn = false; // the maps hold a frame's casters (shadowUpdatesEnabled 0 keeps them)
	Vec3f m_shadowStaticCenter;
	size_t m_shadowStaticInstances = 0; // m_instances' count when the static map was drawn
	ShadowUniforms m_shadowUniforms;
	void renderShadows(SDL_GPUCommandBuffer* commands, const Camera& camera, const scene::LightSettings& lights,
		float seconds);
	void drawShadowCasters(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* map, bool statics, float seconds);
	// The casters of one map (statics or the dynamic objects) into `pass`
	// as seen by `vp`, over a region `regionRadius` metres across its half.
	void drawShadowCasterInstances(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& vp,
		float regionRadius, bool statics, float seconds, size_t& casters, size_t& draws);
	// After binding a lit pipeline: its Shadows block at uniform `slot` and
	// the maps (and the hemi map) from sampler `firstSampler`.
	void useShadows(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, uint32_t slot, uint32_t firstSampler,
		bool hemi, bool undergrowth = false);

	// The hemi map (HemiMapManager.setBaseHemiMap).
	SDL_GPUTexture* m_hemiMap = nullptr;
	// Its alpha on the CPU (the particles' calcParticleLighting) and the
	// share of the sun there (1 without a map).
	std::vector<uint8_t> m_hemiAlpha;
	uint32_t m_hemiAlphaSize = 0;
	float hemiShadowAt(float x, float z) const;
	void loadHemiMap(const LevelSources& sources);
	// The Titan interiors' hemi maps (HemiMapManager.loadTitanHemiMap),
	// sampled on the CPU as RendDX9 does (0x100ecb10), and this frame's
	// placement of each in its Titan (0x100eda70).
	struct TitanHemiMap {
		std::vector<uint8_t> rgba; // the top level, RGBA8
		uint32_t width = 0, height = 0;
		float offset[3] {};
		float size = 0;
		int team = 0; // the Titan's team (1 PAC, 2 EU)
		bool placed = false;
		Vec3f origin;    // the Titan's position
		Vec3f axes[3];   // its rotation's rows
	};
	std::vector<TitanHemiMap> m_titanHemiMaps;
	// A Titan's baked maps by prefix ("as_titan", "eu_titan") and LOD (-1 the interior), null when missing.
	std::map<std::string, SDL_GPUTexture*> m_titanLightmaps;
	SDL_GPUTexture* titanLightmap(const LevelSources& sources, const std::string& geometry, int lod);
	// The camera inside a Titan this frame (the object drawer's slot 0x40,
	// TitanParts.h), and the hull parts' LOD pairs.
	bool m_cameraInTitan = false;
	float m_titanBlend = 0;           // the inside-Titan blend, 0..1 (0x10029b70)
	uint64_t m_titanBlendTicks = 0;
	TitanExteriorLods m_titanExteriorLods;
	bool cameraInTitan(const Camera& camera) const;
	void loadTitanHemiMaps(const LevelSources& sources);
	void placeTitanHemiMaps(const Camera& camera);
	// HemiMapConstantColor and HeightOverTerrain of a bundled or skinned
	// instance this frame (LightingUniforms::hemiObject).
	void hemiObjectFor(const Instance& instance, const GpuMesh& mesh, float out[4]) const;
	// The light manager's SimpleShadowmap (SimpleShadowmap.h, 0x100aa290)
	// and a bundled or skinned mesh's factor on its sun and specular
	// colours, as LightingUniforms::layers[3] (0 none, else 1 + the factor).
	SimpleShadowmap m_simpleShadowmap;
	void loadSimpleShadowmap(const LevelSources& sources);
	float simpleShadowFor(const Mat4& world, bool skinned, bool shadowCaster) const;

	// The fog the camera is in this frame (Fog.h; draw()).
	ViewFog m_viewFog;

	// The sky's cloud layers and sun flare.
	SDL_GPUTexture* m_cloudTextures[2] = {};
	int m_cloudLayers = 0;
	float m_cloudOffsets[4] {};
	uint64_t m_lastSkyTicks = 0;
	SDL_GPUTexture* m_flareTexture = nullptr;
	const GpuMesh* m_flareMesh = nullptr;
	SDL_GPUBuffer* m_flareVertices = nullptr;
	void buildSkyLayers(const LevelSources& sources);
	void drawSky(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const Camera& camera);
	void drawSunFlare(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const Camera& camera);

	// The post-production (LevelRendererPost.cpp): the world drawn into
	// m_sceneColor, the bloom chain at a quarter of its size, the
	// tinnitus's last frames, the cloaked meshes' mask; then post.frag into
	// the target, the HUD and menu over it.
	SDL_GPUTexture* m_sceneColor = nullptr;
	uint32_t m_sceneSize[2] {};
	SDL_GPUTexture* m_bloomTargets[2] = {};
	uint32_t m_bloomSize[2] {};
	SDL_GPUTexture* m_history[4] = {};
	int m_historyNext = 0;
	bool m_historyValid = false; // the frames above hold a running tinnitus's
	SDL_GPUTexture* m_camoMask = nullptr;
	SDL_GPUTexture* m_postTextures[4] = {}; // noise, random, frame, scanline
	// One EMP flicker and swing for the process (RendDX9's globals).
	static EmpScreenState& empScreen()
	{
		static EmpScreenState state;
		return state;
	}
	PostProductionState m_postState {&empScreen()};
	uint64_t m_lastPostTicks = 0;
	std::vector<DrawItem> m_cloakedList;
	bool postEnabled() const;
	void ensurePostTargets(uint32_t width, uint32_t height);
	void loadPostTextures(const LevelSources& sources);
	// Draws the cloaked meshes into the mask (third-person against the world's
	// depth, first-person with its own cleared depth and projection;
	// multisampled, into m_multisampleCamo resolved to the mask).
	void drawCamouflage(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* depth, const Mat4& viewProjection, float seconds,
		bool firstPerson, const Camera& camera, float aspect);

	// The antialiasing (VideoSettings.setAntialiasing, GpuContext::
	// setWorldSamples): with more than one sample the world, shimmer,
	// camouflage and first-person passes draw into these multisampled
	// targets, their colour resolved into the scene texture (or the
	// target without the post-production) as RendDX9 StretchRects its
	// multisampled back buffer into the scene texture (0x1002cef0). The
	// HUD and menu keep the single-sampled target and its depth-stencil.
	SDL_GPUTexture* m_multisampleColor = nullptr;
	SDL_GPUTexture* m_multisampleDepth = nullptr;
	SDL_GPUTexture* m_multisampleCamo = nullptr;
	uint32_t m_multisampleSize[3] {}; // width, height, samples
	void ensureMultisampleTargets(uint32_t width, uint32_t height, uint32_t samples);
	void releaseMultisampleTargets();
	// Alpha to coverage while the world is multisampled (0x1000b500 and
	// +0x50a: SDL GPU has it on every backend).
	bool alphaToCoverage() const { return m_gpu.coverageMeshPipeline() && m_gpu.coverageUndergrowthPipeline(); }
	// The level was loaded antialiased: the trees' and the undergrowth's
	// plain textures (0x10151830, 0x1008c7e0, 0x101100d0).
	bool m_coverageTextures = false;
	// The bloom chain and the tinnitus's history from m_sceneColor, then
	// the post pass into `pass` (already begun on the target).
	// The post-production's state for this frame (before the overlay: the
	// name tags take its EMP), then its GPU passes.
	void stepPost();
	PostUniforms m_postFrame;
	PostUniforms preparePost(SDL_GPUCommandBuffer* commands, bool cloaked);
	void drawPost(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const PostUniforms& uniforms);
	void fullscreenPass(SDL_GPUCommandBuffer* commands, SDL_GPUTexture* target, SDL_GPUTexture* source,
		const BloomUniforms& uniforms);
	void releasePostTargets();

	// ---- the enhanced mode (Enhanced/LevelRendererEnhanced.cpp) ----------
	// Not retail: with enhanced.enabled (Scene/EnhancedSettings.h) a depth
	// prepass with view-space normals and motion vectors, GTAO on the lit
	// shaders' ambient term, TAA before the post-production, cascaded sun
	// shadows. Off, none of it runs and the frame is drawn as before.
	struct Enhanced {
		bool on = false; // this frame's passes
		bool taa = false, ssao = false, csm = false, prepass = false;
		// The moving meshes' motion drawn over the camera's: for TAA, or for
		// RTAO's denoiser (enhanced.rtaoMotion 1) with TAA off.
		bool motionVectors = false;
		bool motionCut = false; // the camera cut: this frame's motion is none (previousViewProjection reset)
		bool titanShadows = false, particleShadows = false, particleVertexShadows = false, particleLights = false;
		bool jittered = false;
		Mat4 jitter;                 // post-multiplied onto the view-projections
		Mat4 projection;             // the world's, unjittered
		Mat4 view;
		Mat4 viewProjection;         // unjittered
		Mat4 previousViewProjection; // last frame's, unjittered
		bool previousValid = false;
		Vec3f previousEye;
		bool previousOverhead = false;
		unsigned frame = 0;
		uint32_t size[2] {};
		SDL_GPUTexture* depth = nullptr;       // the prepass's (the shadow maps' depth format)
		SDL_GPUTexture* normalDepth = nullptr; // view-space normal, linear depth
		SDL_GPUTexture* motion = nullptr;      // uv now less uv last frame
		SDL_GPUTexture* aoRaw = nullptr;
		SDL_GPUTexture* ao = nullptr;
		SDL_GPUTexture* history[2] = {};       // TAA's resolves
		int historyNext = 0;
		bool historyValid = false;
		bool aoBound = false; // useShadows binds the AO (the world's opaque draws), else white
		// The cascades: two atlases of 2 x 2 (the dynamic objects', the
		// static meshes' and the terrain's), each cascade `cascadeSize` texels;
		// the dynamic one has a third row, the Titans' hulls past the cascades.
		SDL_GPUTexture* cascadeDynamic = nullptr;
		SDL_GPUTexture* cascadeStatic = nullptr;
		SDL_GPUTexture* cascadeStaticMeshes = nullptr; // cached depth before adding morphing terrain
		uint32_t cascadeSize = 0;
		Mat4 cascadeViewProjection[4];
		float cascadeRadius[4] {};
		Mat4 staticViewProjection[4];
		std::array<float, 9> staticTerrainLodInputs {};
		bool staticTerrainDrawn = false;
		bool staticValid = false;
		bool staticMeshesValid = false;
		size_t staticInstances = 0;
		EnhancedShadowUniforms shadows;
		// enhanced.rtao (Enhanced/RayTracing): the AO ray traced in compute in
		// place of GTAO. The BVH of the static opaque meshes and the terrain,
		// its GPU buffers and the AO target exist only while it is on.
		bool rtao = false;
		std::shared_ptr<rt::RtGpu> rt;
		std::shared_ptr<rt::MeshCache> rtMeshes;
		SDL_GPUTexture* rtRaw = nullptr;
		// enhanced.rtaoResolutionScale 0.5: the half G-buffer and AO, upsampled
		// into rtRaw; made on first use, released at 1.
		std::shared_ptr<rt::RtHalfRes> rtHalf;
		bool rtHalfFailed = false; // no pipelines or targets for it: the full size from then on
		// enhanced.gtaoResolutionScale 0.5: GTAO into gtaoHalfRaw on the half
		// grid, blurred there and upsampled into gtaoUp (R32F: R8 takes no
		// storage writes), which the lit variants then read in ao's place.
		std::shared_ptr<rt::RtHalfRes> gtaoHalf;
		bool gtaoHalfFailed = false; // no pipelines or targets for it: the full size from then on
		SDL_GPUTexture* gtaoHalfRaw = nullptr;
		SDL_GPUTexture* gtaoUp = nullptr;
		uint32_t gtaoSize[2] {};
		SDL_GPUTexture* aoSampled = nullptr; // this frame's AO for the lit variants: ao or gtaoUp
		uint32_t rtSize[2] {};
		uint64_t rtBuiltSignature = 0; // the static instances (meshes and placements) at the build
		uint64_t rtSeenSignature = 0;  // and this frame (rebuilt once it holds for kRtSettle frames)
		unsigned rtSettled = 0;
		bool rtBuilt = false;
		bool rtFailed = false;    // the backend took no compute pipelines: GTAO from then on
		// enhanced.rtaoDynamic: the moving geometries' BLASes, the scene's CPU
		// side and the moving objects' tree; a newly read geometry rebuilds
		// the scene once none has come for kRtSettle frames (rtDynamicQuiet).
		std::shared_ptr<rt::DynamicMeshes> rtDynamic;
		unsigned rtDynamicQuiet = 0;
		RtaoDynamicStats rtDynamicStats;
		// The last frame RTAO ran, and its view: the denoiser's history
		// reprojects from it (a gap, as in the commander's view, starts over).
		unsigned rtLastFrame = 0;
		bool rtLastValid = false;
		bool rtLastHalf = false;
		Mat4 rtLastView, rtLastProjection;
		float rtLastJitter[2] {};
	};
	Enhanced m_enh;
	// What the bloom, the tinnitus's history and post.frag read: the scene,
	// or TAA's resolve of it.
	SDL_GPUTexture* m_postSource = nullptr;
	// Picks this frame's passes, before the world's targets: true when the
	// lit variants draw (the world single-sampled, GpuContext::setWorldSamples).
	bool planEnhancedFrame(uint32_t width, uint32_t height, bool overhead, bool post);
	// TAA's jitter and the motion's views (before the view-projection is made).
	void beginEnhancedFrame(const Camera& camera, uint32_t width, uint32_t height, bool overhead,
		const Mat4& projection);
	void renderCascades(SDL_GPUCommandBuffer* commands, const Camera& camera, const scene::LightSettings& lights,
		float seconds, float aspect);
	// Depth, then normals and motion, then the AO (the world pass reads it).
	void renderEnhancedPrepass(SDL_GPUCommandBuffer* commands, const Camera& camera, const Mat4& viewProjection,
		float seconds, float aspect);
	// The same terrain as the color pass, culled against the light for casters.
	void drawTerrainDepth(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Camera& camera,
		const Mat4& viewProjection, bool shadowCaster);
	void resolveTaa(SDL_GPUCommandBuffer* commands);
	void endEnhancedFrame(const Camera& camera, bool overhead);
	void useEnhancedShadows(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, uint32_t slot, uint32_t firstSampler,
		bool hemi, bool undergrowth);
	void ensureEnhancedTargets(uint32_t width, uint32_t height);
	void releaseEnhancedTargets();
	// enhanced.rtao: its pipelines, target and scene for this frame (false:
	// GTAO draws), and the scene's BVH from the level's static meshes and terrain.
	bool planRtao(uint32_t width, uint32_t height);
	void buildRtScene(bool dynamic, bool skinned);
	void releaseRtao();
	// enhanced.gtaoResolutionScale 0.5's half grid and targets (LevelRendererEnhanced.cpp).
	rt::RtHalfRes* ensureGtaoHalf(uint32_t width, uint32_t height);
	void releaseGtaoHalf();
	// enhanced.rtaoDynamic: the moving objects placed in the scene's room
	// and uploaded on `commands` (before the RTAO passes).
	void placeRtDynamic(SDL_GPUCommandBuffer* commands, uint32_t cullStep);
	// enhanced.rtaoSkinned: the drawn soldiers' BLASes into the deformable
	// room (written by rt_skin.comp) and among the moving objects.
	void placeRtSkinned(SDL_GPUCommandBuffer* commands, const rt::View& view, uint32_t cullStep);
	// Records the RTAO passes into m_enh.rtRaw (the prepass's normals read);
	// false when the GPU took none (GTAO this frame).
	bool dispatchRtao(SDL_GPUCommandBuffer* commands);

	GpuContext& m_gpu;
	std::map<std::string, std::unique_ptr<GpuMesh>> m_meshes; // by geometry name (lower case)
	std::map<std::string, SDL_GPUTexture*> m_textures;         // by path (lower case)
	std::string m_textureSuffix; // texturemanager.customTextureSuffix at the build (TextureSuffix.h)
	std::map<std::string, SDL_GPUTexture*> m_cubeTextures;     // by path (lower case)
	std::map<SDL_GPUTexture*, std::array<uint32_t, 2>> m_textureSizes; // width, height (the parallax's scale)
	// texture()'s front cache by the path as asked and the class (the mip
	// skip it was loaded with, the texture).
	std::array<std::unordered_map<std::string, std::pair<int, SDL_GPUTexture*>>, 16> m_texturesByPath;
	std::map<std::string, std::shared_ptr<anim::Skeleton>> m_skeletons;
	std::map<std::string, std::shared_ptr<anim::Animation>> m_animations;
	std::vector<Instance> m_instances;
	const LevelSources* m_sources = nullptr;
	std::vector<uint32_t> m_knownObjects; // sorted ids of objects already added
	std::map<std::string, AtlasEntry> m_lightmapAtlas; // "<geometry>=<lod>=<x>=<y>=<z>" -> atlas
	std::vector<TerrainPatch> m_terrain; // row-major from the -x/-z corner
	int m_patchesPerSide = 0;
	float m_patchOrigin[2] {}; // world x, z of the terrain's corner
	float m_patchSize = 0;     // metres
	std::vector<Road> m_roads; // in drawing order (priority)
	std::map<std::string, RoadLook> m_roadLooks; // by geometry template (lower case)
	struct UndergrowthPatchBuffers {
		SDL_GPUBuffer* vertices = nullptr; // null when the patch is empty
		SDL_GPUBuffer* indices = nullptr;
		uint32_t indexCount = 0;
		// The patch's bounding sphere (the box of its plants over the patch,
		// 0x1010a9a0 / 0x101a7b10): xyz centre, w radius; the lights' pick.
		float sphere[4] {};
	};
	std::unique_ptr<terrain::UndergrowthGenerator> m_undergrowth;
	float m_undergrowthViewDistance = 0;
	float m_undergrowthFadeScale = 0;
	float m_undergrowthSwayScale = 0;
	terrain::UndergrowthSway m_undergrowthSway; // the 16 offsets, advanced each frame
	uint64_t m_undergrowthSwayTicks = 0;
	float m_undergrowthAlphaRef = 0;
	SDL_GPUTexture* m_undergrowthAtlas = nullptr;
	std::map<int, UndergrowthPatchBuffers> m_undergrowthPatches; // by patch index
	// This frame's particles: one buffer, drawn in groups.
	struct ParticleGroup {
		SDL_GPUTexture* texture;
		bool additive;
		uint32_t firstVertex;
		uint32_t vertexCount;
		bool repeat = false; // trails tile their texture along themselves
		// Decals: the normal map of the group's normal-mapped decals (Decals.fx
		// technique 2, decalNormalMapName); null for the plain ones.
		SDL_GPUTexture* normalMap = nullptr;
		// Fixed-function fog: Trail.fx and NonScreenAlignedParticles.fx set
		// FogEnable TRUE; RendDX9 0x1012f750 enables it for the normal-blend
		// sprites (ParticleFog.h); the additive techniques, like Rain.fx, set
		// it FALSE.
		bool fogged = false;
		// Screen-aligned sprites: four vertices each (corners 0..3), drawn
		// with GpuContext::quadIndices; otherwise a triangle list.
		bool quads = false;
	};
	SDL_GPUBuffer* m_particleVertices = nullptr;
	// The heat shimmer's sprites (ParticleHeatShimmer) and the copy of the
	// scene they displace.
	SDL_GPUBuffer* m_shimmerVertices = nullptr;
	std::vector<ParticleGroup> m_shimmerGroups;
	SDL_GPUTexture* m_shimmerSource = nullptr;
	uint32_t m_shimmerSize[2] = {0, 0};
	void buildShimmer(const Camera& camera);
	void drawShimmer(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const Camera& camera, uint32_t width, uint32_t height);
	std::array<float, 3> particleLight(const effects::Vec3& at, float lightMapOffset) const;
	// The particle manager's settings in use (VideoSettings' effects row applied).
	scene::ParticleSystemSettings m_particleSettings;
	// The undergrowth's view distance: Undergrowth.cfg's times VideoSettings'
	// terrain quality (undergrowth.viewDistanceScale 0.5 / 0.75 / 1, 0x10010040).
	float undergrowthViewDistance() const;
	effects::ParticleView particleView(const Camera& camera) const;
	struct OverlayGroup {
		SDL_GPUTexture* texture;
		uint32_t firstVertex;
		uint32_t vertexCount;
		int blend[2] = {0, 0}; // HudQuad::blend (Meme source, destination)
	};
	SDL_GPUBuffer* m_overlayVertices = nullptr;
	// The menu layer: its triangles by texture, and the textures of images
	// made in memory (released when their image goes).
	struct MenuGroup {
		SDL_GPUTexture* texture;
		bool repeat;
		uint32_t firstVertex;
		uint32_t vertexCount;
		ui::MenuBatch::Stencil stencil = ui::MenuBatch::Stencil::Off; // its mask state
		int stencilLevel = 0;
	};
	SDL_GPUBuffer* m_menuVertices = nullptr;
	std::vector<MenuGroup> m_menuGroups;
	float m_menuSize[2] = {1024, 768};
	struct MenuTexture {
		std::weak_ptr<const ui::MenuImage> image;
		SDL_GPUTexture* texture;
	};
	std::map<const ui::MenuImage*, MenuTexture> m_menuTextures;
	SDL_GPUTexture* menuTexture(const std::shared_ptr<const ui::MenuImage>& image);
	void buildMenu(float seconds);
	std::vector<OverlayGroup> m_overlayGroups;
	std::vector<Vertex> m_overlayScratch; // buildOverlay's vertices, reused each frame
	uint64_t m_lastOverlayTicks = 0;
	uint64_t m_lastMenuTicks = 0;
	void buildOverlay();
	std::vector<effects::DecalVertex> clipDecalToTerrain(const terrain::Heightmap& ground, const effects::Decal& decal,
		float normalOffset);
	// renderer.drawFps's text (0x10027570: "%.1f / %.1f", the frame's
	// milliseconds and its frames a second, at 6, 6), in the debug text's
	// font (Fonts/system_8x11.dif); the frame time is the time between draws.
	struct FpsText;
	std::unique_ptr<FpsText> m_fpsText;
	void appendFpsText(std::vector<hud::HudQuad>& quads);
	std::vector<ParticleGroup> m_particleGroups;
	// aspect: the view's height / width (the distance LOD's screen factor).
	void buildParticles(const Camera& camera, float aspect);
	// This frame's point lights (the effects' LightSources nearest the
	// camera), copied into the lit shaders' uniforms.
	std::vector<effects::PointLight> m_pointLights; // this frame's listed lights (collectPointLights)
	std::vector<ListedLight> m_listedLights;        // the same, for the meshes' picks
	std::vector<int> m_cameraLights;                // the nearest the camera of them (applyPointLights)
	std::vector<int> m_terrainLights;               // the Point ones nearest the camera (applyTerrainLights)
	// Every placed dynamic light, owner-grouped, for the Titan-interior statics (pickOwnedLights); their
	// PointLights follow the listed ones in m_pointLights from m_ownedBase.
	std::vector<ListedLight> m_ownedLights;
	std::map<std::pair<uint32_t, std::string>, int> m_lightOwners; // (object, parent template path) -> owner
	size_t m_ownedBase = 0;
	LightLimits m_lightLimits;
	MsvcRand m_flickerRand;
	Frustum m_frameFrustum;
	void collectPointLights(const Camera& camera);
	// The LightSources in the placed objects' template trees (the levels'
	// light bundles: ambient_small, houselight_big ...; lights carried by
	// vehicles), placed with their objects each frame.
	struct ObjectLight {
		uint32_t object = 0;
		Mat4 local; // in the object's space
		effects::LightSourceLook look;
		std::string parent; // its parent's template path from the root's child ('' the root), as Instance::source
	};
	std::vector<ObjectLight> m_objectLights;
	void applyPointLights(LightingUniforms& uniforms) const;
	// The terrain's lights (MeshLights.h, 0x100b4d80): lightCount.x of them,
	// xyz position, w 1 / range2^2, colour.
	void applyTerrainLights(LightingUniforms& uniforms) const;
	// An undergrowth patch's (0x1010e270): the picked ones' position, 1 /
	// range2^2 and colour.
	void applyUndergrowthLights(LightingUniforms& uniforms, const int* picked, int count) const;
	// A mesh's picked lights (MeshLights.h), lightCount.y its kind + 1.
	void applyMeshLights(LightingUniforms& uniforms, const int* picked, int count, LightedMesh kind) const;
	// mesh.frag's samplers 8-10: a static material's detail and crack
	// normal maps (flat without) and this frame's envmap.
	void bindMeshLayers(SDL_GPURenderPass* pass, const Submesh* submesh, SDL_GPUTexture* envMap) const;
	void bindMeshLayers(SDL_GPURenderPass* pass, const Submesh* submesh) const { bindMeshLayers(pass, submesh, m_envMap); }
	// This frame's decals: one buffer, drawn in groups by texture.
	SDL_GPUBuffer* m_decalVertices = nullptr;
	std::vector<ParticleGroup> m_decalGroups;
	// The first person zoomed this frame: its particles take the
	// first-person meshes' view, else the world's (0x100990b0).
	bool m_firstPersonZoomed = false;
	void buildDecals();
	// Mesh particles (MeshParticleSystems) of the effect managers.
	void drawMeshParticles(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const scene::LightSettings& lights, std::initializer_list<const effects::EffectManager*> managers);
	// Effect managers' particles into a buffer (released and rebuilt).
	void buildParticleBuffer(std::initializer_list<const effects::EffectManager*> managers, SDL_GPUBuffer*& buffer,
		std::vector<ParticleGroup>& groups, const Camera& camera, bool weather = false, bool zoomed = false,
		float aspect = 0); // aspect > 0: counts the overdraw (BF2142_FRAME_STATS)
	void countParticleCoverage(const std::vector<Vertex>& vertices, const std::vector<ParticleGroup>& groups,
		const Camera& camera, float aspect) const;
	// Rain and snow (LevelSources::rain), stepped by buildParticles.
	effects::Weather m_weather;
	uint64_t m_lastWeatherTicks = 0;
	void drawParticles(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Mat4& viewProjection,
		const Camera& camera, const scene::LightSettings& lights, SDL_GPUBuffer* buffer,
		const std::vector<ParticleGroup>& groups);
	// The first-person pass (FirstPersonScene).
	void drawFirstPerson(SDL_GPUCommandBuffer* commands, SDL_GPURenderPass* pass, const Camera& camera,
		float aspect, const scene::LightSettings& lights);
	SDL_GPUBuffer* m_firstPersonParticleVertices = nullptr;
	std::vector<ParticleGroup> m_firstPersonParticleGroups;
	FirstPersonScene m_firstPerson;
	Mat4 m_firstPersonViewAdjustment;
	bool m_hasFirstPerson = false;
	const GpuMesh* m_skyMesh = nullptr;
	SDL_GPUTexture* m_skyTexture = nullptr;
	float m_skyRotation = 0;
	SDL_GPUBuffer* m_terrainIndices = nullptr;
	SDL_GPUBuffer* m_terrainLodIndices = nullptr; // terraindata.raw's shared LOD index buffer
	// The sea: grids over the heightmaps (16-bit indices each) and a ring
	// beyond them to the horizon.
	struct WaterBlock {
		SDL_GPUBuffer* vertices = nullptr;
		SDL_GPUBuffer* indices = nullptr;
		uint32_t indexCount = 0;
		SDL_GPUTexture* lightmap = nullptr; // the terrain patch's; none outside the primary heightmap
		Vec3f boundsMin, boundsMax;
	};
	std::vector<WaterBlock> m_waterBlocks;
	std::vector<SDL_GPUTexture*> m_waterFrames; // the normal map frames (Textures/waterbump)
	SDL_GPUTexture* m_waterEnvMap = nullptr;     // <level>/Water/envmap.dds, a cube map
	// The level's envmaps (EnvMaps.h) and the one nearest the camera this
	// frame (null: none, the materials drawn without).
	struct EnvMap {
		EnvMapEntry entry;
		SDL_GPUTexture* cube = nullptr;
	};
	std::vector<EnvMap> m_envMaps;
	SDL_GPUTexture* m_envMap = nullptr;
	// The Titan interiors' cube (EnvMapManager +0x6c,
	// "common/textures/indoorenvmap", 0x10063900).
	SDL_GPUTexture* m_indoorEnvMap = nullptr;
	SDL_GPUTexture* m_waterVolume = nullptr;     // Textures/watervolume.dds (the 3D variants)
	struct SurroundingPatch {
		SDL_GPUBuffer* vertices = nullptr;
		SDL_GPUTexture* colormap = nullptr;
		SDL_GPUTexture* lowComponent = nullptr;
		Vec3f boundsMin, boundsMax;
	};
	std::vector<SurroundingPatch> m_surrounding;
	SDL_GPUBuffer* m_surroundingIndices = nullptr;
	uint32_t m_surroundingIndexCount = 0;
	SDL_GPUTexture* m_lowDetailTexture = nullptr; // <level>/lowDetailTexture.dds
	float m_farTiling[4] {};                      // side x, side y, top, y offset
	float m_surroundingFarTiling[4] {};           // STFARTEXTILING (0x100af7e0)
	float m_surroundingTexScale = 0;              // STTEXSCALE.x: world metres to its low-detail coordinates
	float m_terrainExtent = 0;                    // the primary heightmap's size in metres
	std::array<float, 4> m_terrainWater {};       // TerrainWaterColor (rgb), WaterHeight (w; below -1e8: none)
	const scene::WaterSettings* m_water = nullptr;
	Uint64 m_startTicks = 0;
	SDL_GPUTexture* m_detailLayers[kMaxDetailLayers] = {};
	float m_detailTiling[kMaxDetailLayers] = {};
	// The layers' passes (terrain.frag, 0x1014e570): per layer the side
	// tiling, the y offset and the kind (TerrainLayerKind), and the side
	// textures ("<texture>_side", 0x100b2bdc) of the first two
	// side-projected layers that have one (the terrain pipeline's last two
	// samplers; no shipped layer has one).
	static constexpr int kMaxDetailSides = 2;
	float m_detailLayerInfo[kMaxDetailLayers][4] = {};
	SDL_GPUTexture* m_detailSides[kMaxDetailSides] = {};
	std::array<float, 3> m_terrainSunColor {};
	std::array<float, 3> m_terrainGIColor {};
	bool m_terrainColorsFromData = false;
	uint32_t m_terrainIndexCount = 0;
	Vec3f m_center;
	LevelStats m_stats;
};

} // namespace dice::hfe::render
