#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <map>
#include <vector>

#include "core/math.h"
#include "original/chunk.h"

namespace et::original {
// Contents of a .Scn / .Sco / .4X3 file, in original units (centimetres, Z up,
// right-handed). Index references are -1 when absent.
struct SceneTexture {
    enum class Format { Bc1, Bc3, Rgba };
    struct Level { std::uint32_t offset, size; };
    std::string name;
    Format format = Format::Bc1;
    std::uint32_t width = 0, height = 0;
    std::vector<Level> levels;  // into `pixels`
    Bytes pixels;
    int addressU = 1, addressV = 1;  // D3DTADDRESS: 1 wrap, 2 mirror, 3 clamp
};

struct SceneMaterial {
    // Bits of the original "type" field.
    // Orig: fnx_dx7.dll 0x100011D0, 0x10001300, 0x100013F0; fnx_core.dll 0x10022DA0
    static constexpr std::uint32_t kLit = 0x1;        // uses vertex colour + specular
    static constexpr std::uint32_t kCutout = 0x8;     // alpha test, still writes depth
    static constexpr std::uint32_t kBlended = 0x10;   // blended, no depth write
    static constexpr std::uint32_t kTextured = 0xF00;
    std::string name;
    std::uint32_t type = 0;
    float diffuse[3] = {0.5f, 0.5f, 0.5f};
    float opacity = 1;
};

struct SceneVertex {
    Vec3 position, normal;
    float u = 0, v = 0;
    std::uint32_t color = 0xFFFFFFFF;  // ARGB; already combined with the material
    std::uint32_t specular = 0;        // ARGB; added after texturing
    float takes[3] = {1, 1, 1};        // share of the light that its material takes
};

struct SceneBatch {
    int material = -1, texture = -1;
    int srcBlend = 5, dstBlend = 6;  // D3DBLEND
    std::uint32_t first = 0, count = 0;  // range in SceneMesh::indices
};

// A lamp, in scene space. The formula in lightAt() was checked against the
// precomputed colours of objects that list their lamps (average error below 1%).
struct SceneLight {
    enum class Kind { Ambient, Omni, Spot };
    Kind kind = Kind::Ambient;
    float color[3] = {1, 1, 1};  // can be negative
    float strength = 1;
    std::uint32_t id = 0;
    int node = -1;
    bool on = true;
    bool onHero = false;         // Cyprien is in its list of what it lights ("camb")
    Vec3 position, direction;
    bool fades = false;
    bool grows = false;  // from dark near the lamp to full light
    float growStart = 0, growEnd = 0;
    float fadeStart = 0, fadeEnd = 0;
    float cosInner = 0.9f, cosOuter = 0.7f;  // spot: full light inside, none outside
};
// Not clamped: see lightVertex().
Vec3 lightAt(const std::vector<SceneLight>& lights, Vec3 position, Vec3 normal);
// The lamp as the points of an object with this matrix see it. The original uses the
// transposed matrix, also of an enlarged or reduced object: there its place is not right,
// and a spot lights another cone, or nothing.
// Orig: fnx_core.dll 0x10010F90 (matrix), 0x1003E240; fnx_dx7.dll 0x1000ED5B, 0x10011E4D
SceneLight seenFrom(SceneLight light, const Mat4& object);
// Adds light to precomputed colours (ARGB); what is too much for the first goes to the
// second, which is added after texturing. Orig: fnx_core.dll 0x1003A340, 0x1003A620
void lightVertex(Vec3 light, std::uint32_t& color, std::uint32_t& specular);

struct SceneMesh {
    int node = -1;
    std::vector<SceneVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<SceneBatch> batches;
    // Per vertex: which position and which texture coordinates of the file it was made of.
    std::vector<std::array<std::uint32_t, 2>> sources;
    // Skinned meshes only: node per vertex. Positions are local to that node.
    std::vector<int> bones;
    // Indices in Scene::lamps: those that light it while playing, and those its colours were
    // computed with (only needed when it has no such colours).
    std::vector<int> lights, bakedLights;
    bool coloured = false;  // the file has precomputed colours
};

struct SceneNode {
    std::string name;
    std::uint32_t id = 0;
    int parent = -1;
    bool visible = true;
    float fov = 0;          // of a camera: across a picture of 4:3, in radians
    bool animated = false;  // moved by an animation, or below such a node
    bool billboard = false; // turns towards the camera
    // `user` ("usrm") comes before `local`, which is what animations change; children inherit both.
    // Orig: fnx_core.dll 0x1000C360 FNXC_NODE::Update
    Mat4 user = Mat4::identity(), local = Mat4::identity(), world = Mat4::identity();
    bool hasUser = false;
    // The game moves things by `user`: what has none starts with its own matrix there.
    // Orig: EvilTwin.exe 0x004C9580
    void takeUser() {
        if (hasUser) return;
        hasUser = true;
        user = local;
        local = Mat4::identity();
    }
    // Offset of the visible part only; children do not inherit it.
    // Orig: fnx_core.dll 0x10006480 FNXC_NODE::Update_Object_TM
    Mat4 pivot = Mat4::identity();
    Mat4 object() const { return pivot * world; }
};

// The space of a trigger: a tree of planes with inside and outside leaves ("root"
// in "BSP " of a "SECT"). Found by comparing the trees of all 1214 triggers with
// their bounding spheres.
struct SceneZone {
    static constexpr int kInside = -1, kOutside = -2;
    struct Split { Vec3 normal; float distance; int front, back; };  // child: index or one of the above
    std::uint32_t id = 0;  // of the "CTR\xC7" that a trigger refers to
    std::string name;
    int node = -1;         // space the planes are in
    std::vector<Split> splits;
    Vec3 centre;           // of the bounding sphere
    float radius = 0;
    bool contains(Vec3 p) const;
};

struct SceneCollider {
    int node = -1;        // vertices are local to this node
    bool solid = true;    // off: only once the game logic asks for it
    bool volume = false;  // one of the faces that may cover a way to another level
    bool box = false;     // a plain block of the kind that may be there for something else than standing on
    bool climb = false;   // he can climb it
    bool soft = false;    // he can fall on it from any height
    bool moving = false;  // belongs to an object instead of the level itself
    int owner = -1;       // the node that decides whether it is there, if that is not `node`
    std::vector<Vec3> vertices;
    std::vector<std::array<std::uint32_t, 3>> triangles;
};

// A texture that holds the frames of a short film as a grid ("CMA\xD0", "cmap").
struct Flipbook {
    int texture = -1;
    float frameTime = 0, stepU = 1, stepV = 1;
    int frames = 1;
    // Offset of the frame to show after `seconds`: left to right, top to bottom.
    std::array<float, 2> offset(float seconds) const;
};

// A particle generator ("FXQP" with the settings "cge4"). Lengths in cm.
// Orig: EvilTwin.exe 0x004363A0 (load), 0x0043D4E0 (update), 0x0043B6F0 (size), 0x0043BA10 (alpha)
// A flash of lightning, or a cord of light. Lengths in cm, points in the space of the level.
// Orig: fnx_core.dll 0x1004F0E0 (loading), 0x10081DE0 (fields); EvilTwin.exe 0x0041C2B0 (target)
struct SceneBolt {
    static constexpr std::uint32_t kOffset = 1, kTurnsAlong = 2, kAmbient = 0x20, kJitters = 0x40;
    std::string name;
    std::uint32_t id = 0, target = 0;  // for the game logic; what it follows
    bool atHero = false;               // that is Cyprien
    int node = -1;                     // where it begins
    Vec3 end;                          // where it ends without a target
    float halfWidth = 1, amplitude = 10, roughness = 0.5f, rate = 10;  // new shapes per second
    bool welded = false, curved = false;
    int count = 1, pieces = 32, frames = 1;  // lines, pieces per line, strips in the texture
    int texture = -1, srcBlend = 2, dstBlend = 2;
    std::uint32_t flags = 0;
    Vec3 offset;                  // from the target
    float jumps = 10, reach = 500;  // of a jittering end: per second, and how far
};
struct SceneEmitter {
    std::string name;
    std::uint32_t id = 0;  // for the game logic
    int node = -1;         // where it is
    int texture = -1, srcBlend = 2, dstBlend = 2;
    int maxParticles = 0, burst = 1;
    float rate = 0, lifetime = 1;  // per second; seconds
    Vec3 acceleration;             // cm/s2
    float spin = 0, spinSpread = 0;  // rad/s; with randomSpin spin +- half the spread. Orig: EvilTwin.exe 0x00439E40
    // Speed in a random direction, between these two. Orig: EvilTwin.exe 0x0043A6B0, shape 2
    float scatterMin = 0, scatterMax = 0;
    // Four points in time (0..1 of the lifetime) with a size and an opacity.
    std::array<float, 4> sizeTime{}, alphaTime{}, alpha{1, 1, 1, 1};
    std::array<Vec3, 4> sizes{};
    bool sizeCurve = false, alphaCurve = false, randomSpin = false;

    // The rest is only used by the generators of a level. Orig: EvilTwin.exe 0x004363A0 (load)
    struct Spread {  // a random place or speed
        enum Shape { Box, Ring, Ball, Dome } shape = Box;
        Vec3 box;
        float least = 0, most = 0;
    };
    std::optional<Spread> placeSpread, speedSpread;
    bool placeTurns = false, speedTurns = false;  // along with the node
    Vec3 velocity, accelerationSpread;
    float friction = 0;
    bool once = false;       // only bursts
    bool manual = false;     // switched on it still waits
    bool finishes = false;   // switched off, what flies may finish
    bool ambient = false;    // burns from the start of the level
    bool pulsing = false;    // `pulseOff` seconds not, then `pulseOn` seconds
    float pulseOff = 0, pulseOn = 0;
    float freezeAge = 0;     // stands still from this age on
    std::array<bool, 3> spins{}, orbits{};
    Vec3 spin3, spinSpread3;
    Vec3 pivot, orbit;       // turns around a point at this distance; rad/s
    bool pivotShifts = false;
    bool randomSize = false; // between sizes[0].x and .y
    bool attracts = false;
    Vec3 attractor;
    float attraction = 0;
    bool collides = false, endsOnImpact = false, passes = false;
    int collideEvery = 1, bounces = 0;  // 0: any number
    float radius = 0, damping = 0;
    // Aims at someone: straight, or in a curve that comes down on him; `leads` counts on where he
    // is going. Only when told whom, or when it looks for him itself. Orig: EvilTwin.exe 0x00439FD0
    bool aims = false, lobs = false, leads = false, seeks = false;
    Vec3 aimOffset;          // from his feet
    int mark = -1;           // node that is put where a particle would come down, -1: none
    // How a sprite stands: facing the camera, turning about the x or y axis of the world, or flat.
    enum class Facing { Camera, AboutX, AboutY, Flat } facing = Facing::Camera;

    Vec3 sizeAt(float t) const;
    float alphaAt(float t) const;
};

// A thing to pick up ("ABN\xD3"). Orig: EvilTwin.exe 0x00490120 (load), 0x00490A30 (size)
struct SceneBonus {
    int node = -1;
    std::uint32_t uid = 0;           // for the game logic
    int type = 0, amount = 1;        // "abns"
    float respawn = 0;               // "abn4": seconds until it is back, 0 = never
    float reach = 100;               // "abn5", cm around `middle` above his feet
    Vec3 middle{0, 0, 50};
    // "abn2": it grows from the smallest to the largest scale when the hero is
    // nearer than this distance (cm).
    float scaleFar = 1, scaleNear = 1, scaleDistance = 0;
    float scaleAt(float distance) const {
        if (!(scaleDistance > 0) || distance >= scaleDistance) return scaleFar;
        return scaleFar + (scaleNear - scaleFar) * (scaleDistance - distance) / scaleDistance;
    }
};

struct SceneFog {
    bool visible = false;
    float start = 0, end = 0;
    float color[3] = {};
};

// A ribbon of light drawn behind a node ("ctrl"): between the node and a point of it, as
// they were the last `samples` pictures. Orig: EvilTwin.exe 0x004334E0, 0x00433D60
struct SceneTrail {
    std::uint32_t id = 0;
    int node = -1;
    Vec3 reach;                              // cm, in the node's space
    float head[3] = {1, 1, 1}, tail[3] = {}; // colours
    int samples = 10, steps = 6;             // pictures kept, pieces between two of them
};

struct Scene {
    std::string name;
    float background[3] = {};
    SceneFog fog;
    std::vector<SceneTexture> textures;
    std::vector<SceneMaterial> materials;
    std::vector<SceneNode> nodes;
    std::vector<SceneMesh> meshes;
    std::vector<SceneCollider> colliders;
    std::vector<Flipbook> flipbooks;
    std::vector<SceneEmitter> emitters;
    // Textures that the game itself asks for, by the uid of the "CTEX" on them: what his
    // slingshot shoots while he holds certain things. Index into `textures`.
    std::map<std::uint32_t, int> scenaricTextures;
    std::vector<SceneBolt> bolts;
    std::vector<SceneTrail> trails;
    std::vector<SceneBonus> bonuses;
    std::vector<SceneZone> zones;
    // Objects of the game's own classes that hang on a node ("cust"); the logic
    // refers to nodes through them.
    std::vector<std::pair<std::uint32_t, int>> attachments;
    int findAttached(std::uint32_t id) const;  // node, or -1
    const SceneEmitter* findEmitter(std::string_view name) const;
    std::vector<std::string> warnings;

    int findNode(std::string_view name) const;
    // Positions in scene space for the current node transforms.
    void pose(const SceneMesh& mesh, std::vector<Vec3>& positions, std::vector<Vec3>& normals) const;
    // Is `node` the same as `ancestor` or somewhere below it?
    bool isBelow(int node, int ancestor) const;
    std::vector<SceneLight> lamps;  // of all objects; the game logic changes them
    void placeLamps();  // after their nodes moved
    void updateWorld();  // recomputes `world` from `local`; parents come first
};

// Reads every "SCEN" in the file (character files hold more than one).
std::vector<Scene> parseScenes(const Chunk& root);
}  // namespace et::original
