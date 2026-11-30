#include "Hud.h"

#include "Console/Console.h"
#include "Console/ConsoleBinding.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <unordered_set>

namespace dice::hfe::hud {

namespace {

std::string lower(std::string s)
{
	for (char& c : s) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return s;
}

std::string slashes(std::string s)
{
	std::replace(s.begin(), s.end(), '\\', '/');
	return s;
}

const char* kTextureRoot = "Menu/HUD/Texture/";
constexpr float kSatelliteSweepWidth = 150.0f;
constexpr float kMapPulsePeriod = 3.14159265f * 0.5f;

enum NodeType {
	kSplit,
	kTransform,
	kPicture,
	kText,
	kBar,
	kButton,
	kCompass,
	kTransformList,
	kObjectMarker,
	kList,
	kMap,
	kEdit,
	kMouseOver,
	kOccupied,
	kMiniMap,
	kOther,
};

// The roots the scripts hang their nodes from. BF2142.exe has no such
// strings: they are node names in the "Ingame" MemeFile 2.0 (Menu_server.zip,
// a dice::meme tree the HUD manager loads: name records, then each node's
// fields), whose transforms give these places in the 800 x 600 screen:
//   - Global: a split node at the root's 0, 0 (800 x 600); TopLayer: under
//     a TransformNode 0, 0, 800 x 600 (the file also has Top 0, 0, 400 x
//     470 and TopRight 504, 0, 512 x 256, which no script uses);
//   - BottomLeftStatic and BottomRightStatic: under TransformNodes at -1,
//     563 and 401, 563 (400 x 64);
//   - BottomLeftAnimate and BottomRightAnimate: TransformNodes at 350, 10
//     and 10, 10 under a BfTransformNode (factory 0x007edcf0, serializer
//     0x007ed800: its X and Y data, Width / Height, the "Transformed node")
//     whose X is BottomLeft/BottomLeft_XPos (the exe slides it, 0x007a0a90:
//     -295 hidden, -137 with the health panel or a vehicle's, 54 with both;
//     the rewrite keeps -137, the HUD menus' BottomLeftHealthAlpha /
//     BottomLeftVehicleAlpha being set at once) and Y 563, and
//     BottomRight/BottomRight_XPos (the constructor 0x007bee10's 503) and
//     Y 497. No shipped script draws in them (HudElementsPlayer's
//     BottomLeftBar is between beginrem / endrem).
struct Root {
	const char* name;
	int x, y;
};
constexpr Root kRoots[] = {
	{"Global", 0, 0},
	{"TopLayer", 0, 0},
	{"BottomLeftStatic", -1, 563},
	{"BottomLeftAnimate", -137 + 350, 563 + 10},
	{"BottomRightStatic", 401, 563},
	{"BottomRightAnimate", 503 + 10, 497 + 10},
};

} // namespace

struct HudManager::Node {
	std::string name;
	int type = kSplit;
	Node* parent = nullptr;
	std::vector<Node*> children;
	std::unique_ptr<Node> sameNamedList;
	int x = 0, y = 0, w = 0, h = 0;
	float color[4] = {1, 1, 1, 1};
	std::string showVariable;
	struct Logic {
		std::string op; // AND, OR, NOT, EQUAL
		std::string variable;
		float value;
	};
	std::vector<Logic> logic;
	std::string alphaVariable;
	std::string rgbVariables[3];
	std::string posVariables[2];
	float inTime = 0, outTime = 0;
	bool alphaShowEffect = false;
	// Per drawing pass (see frame()):
	float shown[2] = {0, 0};          // 0..1 while fading in or out
	bool started[2] = {false, false}; // the first frame shows or hides at once
	// Pictures and buttons.
	std::string texture;
	std::string textureVariable;
	std::string rotateVariable;
	float rotation = 0;
	std::string buttonTextures[4]; // 1 normal, 2 under the pointer (0 older scripts)
	std::vector<std::pair<int, std::string>> buttonCommands; // (event, console line)
	bool pointerOver = false; // 0x007e9ab0's +0xc2/+0xc3 latch: starts outside
	// Text.
	std::string text;
	std::string textVariable;
	std::string font;
	// setTextNodeStyle's style (0x007af920 picks the node's text drawer):
	// 0 centred lines (0x007da990, drawn by 0x007dab10), 1 right-aligned
	// (0x007ebe60 / 0x007ebf00), 2 left-aligned with word wrap
	// (0x007ec340 / 0x007ec480).
	int alignment = 0;
	// Edit boxes (createEditNode; the HUD manager's edit nodes by data id,
	// slot 0x210 0x007c6d40): 1 the chat's SayAll, 2 the squad name, 3
	// the commander's chat.
	int editData = -1;
	int editMaxLength = 0;
	// Bars: textures 0 (empty) and 1 (full), a value variable 0..1.
	int barType = 3;
	std::string barTextures[2];
	std::string valueVariable;
	int snap = 1; // pixels; the bar constructor's default (0x007eac2c)
	bool inverse = false;
	float spanMin = 0, spanMax = 1;
	// Lists (Bf2NewListBoxNode): rows from the game's data source
	// (setListNodeData). Defaults from createListNode (0x007aeae0).
	int listData = -1;
	float rowHeight = 19;      // 0x18
	float rowSpacing = 0;      // 0x1c (setListNodeRowSpacing)
	bool listSelectable = false; // 0x94 (createListNode's last argument)
	bool listBordered = false; // 0x95 (set by setListNodeBorder)
	std::string listFonts[4];  // setListNodeFont <font> <index>; text picks one with "§n"
	float listBackground[4] = {1, 0, 0, 0};    // 0xa8
	float listBorderColor[4] = {1, 1, 0, 0};   // 0xb8
	float listSelectColor[4] = {1, 1, 1, 0.5f}; // 0xc8
	float listScrollbarColor[4] = {0, 0, 0, 0}; // 0xd8
	float listScrollbarBackground[4] = {0, 0, 0, 0}; // 0xe8
	int listBorder[4] = {0, 0, 0, 0}; // 0x98..: top (the header band), bottom, left, right
	float scrollbarWidth = 0;  // 0x24 (setListNodeScrollbar <width> <margin>)
	float scrollbarMargin = 1; // 0xf8
	bool listOutline = false;  // setListNodeOutline (the data's 0x20)
	// setListNodeConCmd <event> <command>: 1 a click on a row, 2 a double
	// click (the squad menu's SquadMenu.singleClickNew / doubleClickNew).
	std::vector<std::pair<int, std::string>> listCommands;
	// Maps: where the mini and the big map go (from the screen's centre).
	float miniPos[2] = {245, -291}, miniSize[2] = {146, 146};
	float maxiPos[2] = {-122, -271}, maxiSize[2] = {512, 512};
	// Compasses (Bf2CompassNode, a bar node): a strip texture slid by a
	// value variable; createCompassNode <parent> <name> <direction> x y w h
	// <wrap> <snap> (0x007e91c0).
	int compassDirection = 0;  // 0x130: 0 vertical, 3 horizontal
	bool compassWrap = false;  // 0x169
	bool compassSnap = false;  // 0x168
	std::string compassTexture;
	std::string compassSnapTextures[2]; // 0x14c (past the high end), 0x150 (past the low end)
	float compassTextureSize[2] = {0, 0}; // 0x140, 0x144
	// The border of a bar node and so of a compass (+0x74..+0x80, slot
	// 0x100 = 0x007e9270 in both vtables, Bf2BarNode's 0x009bbdd0 and
	// Bf2CompassNode's 0x009bb950): top, bottom, left, right, set by
	// setBarNodeBorder and setCompassNodeBorder alike.
	int border[4] = {0, 0, 0, 0};
	int compassSnapOffset[4] = {0, 0, 0, 0}; // 0x158..0x164
	std::string compassVariable;
	int compassOffset = 0;     // 0x154
	int compassTiltMode = 0;   // 0x170: 2 left, 3 right
	float compassTilt = 0;     // 0x16c
	// setNodeOffset x y (kept apart too: a transform list places the
	// node at its slot plus this).
	int offset[2] = {0, 0};
	// Transform lists (Bf2TransformListNode, 0x007ebcd0; render
	// 0x007eba70): the nodes added (addTransformListNode, slot 0xd4
	// 0x007ebde0) are stacked downwards from the list's position (the
	// position variables, slot 0xd0 0x007eb9d0, else where it was made;
	// plus setTranformListNodeOffset, slot 0xcc 0x007ebd60), each its
	// height plus the list's spacing (createTransformListNode's last
	// argument, +0x24) below the one before.
	std::vector<Node*> listItems;
	int listSpacing = 0;
	int listOffset[2] = {0, 0};
	std::string listPosVariables[2];
	int createdAt[2] = {0, 0};
	// addNodeMoveShowEffect <direction> <distance> (0x007b1f40: a
	// Bf2MoveEffect node, 0x007e4230, above the node): while it fades in
	// or out the node and its children sit `distance` pixels along the
	// direction (radians, 0 to the right, pi/2 down) times what is left of
	// the fade.
	bool moveEffect = false;
	float moveAngle = 0, moveDistance = 0;
	int blend[2] = {0, 0}; // addNodeBlendEffect
	// setNodeTimesBlink <times> <mode> / setNodeIntervalBlink <seconds>
	// (0x007b1c00 / 0x007b1da0, the "<node>BlinkEffect" node's slots 0xdc
	// and 0xd8): once shown the node blinks `times` times, `interval`
	// seconds on and off, then stays.
	int blinkTimes = 0;
	float blinkInterval = 0;
	float shownSince[2] = {-1, -1};
	// setNodeShowConCmd <command> <event> (0x007b0e00: an
	// executeConsoleCommand effect): event 1 runs when the node shows, 0
	// when it hides.
	std::vector<std::pair<int, std::string>> showCommands;
	uint64_t drawnFrame = 0;
	bool wasDrawn = false;
	// Buttons: setButtonNodeMouseArea x y w h (slot 0x104: the clickable
	// rectangle from the node's corner), setButtonNodeAltConCmd (slot
	// 0x100: the right button's commands), setButtonNodeDebug (slot 0x10c).
	bool mouseArea = false;
	int area[4] = {0, 0, 0, 0};
	std::vector<std::pair<int, std::string>> altCommands;
	bool buttonDebug = false;
	// Mouse-over nodes (createMouseOverNode): setMouseOverNodeConCmd
	// <command> <event> (0x007b02a0, slot 0xf8), event 3 on the button's
	// release over the node (the kit screen's drop targets).
	std::vector<std::pair<int, std::string>> mouseOverCommands;
	uint64_t mouseOverFrame = 0;
	// Pictures: setPictureNodeBorder <left> <top> <right> <bottom> and
	// setPictureNodeBorderColor (0x007af640 / 0x007af6d0, slots 0xe4 /
	// 0xe8: lines of those widths in that colour round the picture),
	// setPictureNodeCenterPoint (slot 0xe0, 0x007c6750: the rotation's
	// pivot, about the screen's centre; unset, the picture's centre).
	int pictureBorder[4] = {0, 0, 0, 0};
	float pictureBorderColor[4] = {0, 0, 0, 0};
	bool centerSet = false;
	int center[2] = {0, 0};
	// Text: setTextNodeOutLine <font> (0x007afa40: the outline font, the
	// text node's font object slot 0x5c), setTextNodeOutLineOffset (0x60)
	// and setTruncate (0x68: the text stops at the node's width).
	std::string outlineFont;
	float outlineOffset[2] = {0, 0};
	bool truncate = false;
	// Bars: the border above (the fill keeps its top and bottom, left and
	// right pixels off), setBarNodeIncreaseShow (0x110), setBarNodeSnapDir
	// (0x108), setBarNodeRound <mode> <w> <h> (0x120), kept.
	bool barIncreaseShow = false, barSnapDir = false;
	int barRound = 0;
	float barRoundSize[2] = {0, 0};
	// Occupied nodes (a vehicle's seat dots): the seat (createOccupiedNode's
	// third argument), setOccupiedNodeData (0x007afce0) and
	// setOccupiedNodePosVariable (0x007afc40, slot 0xcc).
	int occupiedSeat = 0;
	int occupiedData = 0;
	int occupiedWidth = 0, occupiedHeight = 0; // createOccupiedNode sprite size, independent of setNodeSize
	// Object markers (Bf2ObjectMarkerNode 0x007e5f30): textures and sizes
	// per state (slots 0xd8 / 0xdc, 4 each), the targets at most (+8, slot
	// 0xc8), the lock-on type (+0x54, 2), the weapon (+0x58), the range cut
	// (+0x61), the labels: on and their variables' prefix (slot 0xd0,
	// 0x007e4bd0: <prefix><n>String, <prefix><n>Show), their offset from
	// the marker (+0x40, -3 0) and their nodes (slot 0xd4 0x007e5cf0).
	std::string markerTextures[4];
	float markerSizes[4][2] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
	int markerObjects = 0;
	int lockOnType = 2;
	int markerWeapon = 0;
	bool markerRange = false;
	bool lockText = false;
	std::string lockTextPrefix;
	float lockTextOffset[2] = {-3, 0};
	std::vector<Node*> lockTextNodes;
};

HudManager::HudManager(Reader reader) : m_reader(std::move(reader))
{
	for (const Root& root : kRoots) {
		Node* node = create(kSplit, "", root.name, root.x, root.y, 800, 600);
		m_roots.push_back(node);
	}
	// The variables GeneralSettings hands the HUD (0x0049bad0), at its
	// defaults (0x0049bdf0) until a profile's are applied: the HUD opaque,
	// the minimap's texture at 170 / 255, its icons opaque, rotating.
	set("MenuBackgroundAlpha", 1);
	set("MenuMapAlpha", 170.0f / 255.0f);
	set("MenuMapIconAlpha", 1);
}

HudManager::~HudManager() = default;

void HudManager::set(const std::string& name, float value) { m_numbers[lower(name)] = value; }
void HudManager::setString(const std::string& name, const std::string& value) { m_strings[lower(name)] = value; }

float HudManager::number(const std::string& name) const
{
	const auto it = m_numbers.find(lower(name));
	return it == m_numbers.end() ? 0.0f : it->second;
}

std::string HudManager::string(const std::string& name) const
{
	const auto it = m_strings.find(lower(name));
	if (it != m_strings.end()) {
		return it->second;
	}
	const auto n = m_numbers.find(lower(name));
	if (n != m_numbers.end()) {
		const float v = n->second;
		return v == std::floor(v) ? std::to_string(static_cast<int>(v)) : std::to_string(v);
	}
	return {};
}

HudManager::Node* HudManager::find(const std::string& name) const
{
	const auto it = m_nodes.find(lower(name));
	return it == m_nodes.end() ? nullptr : it->second.get();
}

bool HudManager::shiftNode(const std::string& name, int dx)
{
	Node* n = find(name);
	if (!n) {
		return false;
	}
	if (n->type == kMap) {
		n->miniPos[0] += static_cast<float>(dx);
		return true;
	}
	if (n->type == kSplit) {
		n->type = kTransform;
		n->x = n->y = 0;
		n->w = 800;
		n->h = 600;
	}
	n->x += dx;
	return true;
}

bool HudManager::spanNode(const std::string& name, int x, int w)
{
	Node* n = find(name);
	if (!n) {
		return false;
	}
	n->x = x;
	n->w = w;
	return true;
}

bool HudManager::repairSupplyLabelOrder()
{
	Node* label = find("CommanderSuppliesLabelNormal");
	Node* ready = find("CommanderSuppliesStatusReady");
	if (!label || !ready || label->type != kText || ready->type != kPicture
		|| !label->parent || label->parent != ready->parent) {
		return false;
	}
	auto& children = label->parent->children;
	const auto text = std::find(children.begin(), children.end(), label);
	const auto picture = std::find(children.begin(), children.end(), ready);
	if (text == children.end() || picture == children.end() || text > picture) {
		return false;
	}
	// Asset correction, not a retail renderer rule: both shipped mods place
	// this label before the opaque ready picture. The other tools put their
	// normal label after it. Preserve every other sibling's relative order.
	std::rotate(text, text + 1, picture + 1);
	return true;
}

HudManager::Node* HudManager::create(int type, const std::string& parentName, const std::string& name, int x, int y,
	int w, int h)
{
	Node* parent = parentName.empty() ? nullptr : find(parentName);
	auto& named = m_nodes[lower(name)];
	// The shipped commander scripts give the member list its picture parent's
	// name. Retail creates a separate child and makes it active for list setters.
	const bool listSharesParentName = parent && parent == named.get() && parent->type == kPicture && type == kList;
	auto& slot = listSharesParentName ? parent->sameNamedList : named;
	if (!slot) {
		slot = std::make_unique<Node>();
	}
	Node* node = slot.get();
	node->name = name;
	node->type = type;
	node->x = x;
	node->y = y;
	node->w = w;
	node->h = h;
	node->createdAt[0] = x;
	node->createdAt[1] = y;
	if (type == kTransformList && std::find(m_transformLists.begin(), m_transformLists.end(), node) == m_transformLists.end()) {
		m_transformLists.push_back(node);
	}
	m_active = node;
	if (parent) {
		if (std::find(parent->children.begin(), parent->children.end(), node) == parent->children.end()) {
			// Reused names may already be reachable from multiple parents.
			// Walk the actual child links before adding a new edge.
			std::vector<Node*> pending {node};
			std::unordered_set<Node*> visited;
			while (!pending.empty()) {
				Node* child = pending.back();
				pending.pop_back();
				if (child == parent) {
					std::fprintf(stderr, "HUD: skipped cyclic link from %s to %s\n", parent->name.c_str(), node->name.c_str());
					return node;
				}
				if (visited.insert(child).second) {
					pending.insert(pending.end(), child->children.begin(), child->children.end());
				}
			}
			parent->children.push_back(node);
			node->parent = parent;
		}
	}
	return node;
}

void HudManager::noteShowCommands(Node* node)
{
	if (std::find(m_showCommandNodes.begin(), m_showCommandNodes.end(), node) == m_showCommandNodes.end()) {
		m_showCommandNodes.push_back(node);
	}
}

const HudFont* HudManager::font(const std::string& path)
{
	const std::string key = lower(slashes(path));
	auto& slot = m_fonts[key];
	if (!slot) {
		// "Fonts/x.dif": the language's own first, then English's (hud::language();
		// the Local fonts exist only per language). Never the 800 x 600 set: the
		// exe's HUD font loader (0x007ee320, 0x007caf00) tries the name, then
		// "Fonts\<GSLanguage>\" and has no resolution folder, so the HUD draws
		// the 1024 fonts (larger glyphs) at every size; only RendDX9's menu fonts
		// (0x10185e90) pick "800" by window width.
		const std::string file = key.substr(key.rfind('/') + 1);
		const std::string folder = "Fonts/" + language() + "/";
		std::string text;
		for (const std::string& candidate : {folder + file, "Fonts/English/" + file, slashes(path)}) {
			if (m_reader && m_reader(candidate, text)) {
				if (auto parsed = parseHudFont(text)) {
					slot = std::make_unique<HudFont>(std::move(*parsed));
					slot->name = candidate.substr(0, candidate.size() - 4); // the .dds beside it
				}
				break;
			}
		}
		if (!slot) {
			slot = std::make_unique<HudFont>(); // missing: draws nothing
		}
	}
	return slot->glyphs.empty() ? nullptr : slot.get();
}

// The show variable and the logic entries are terms ANDed together; an OR
// entry joins the term before it ("NOT AffectedByEMPShow 1" then "OR
// UpdateAllEnabled 1" is one term: either holds). NOT is "!=", and
// GREATER compares the HUD value with the threshold (0x00872580).
bool HudManager::visible(const Node& node) const
{
	bool show = true;
	bool term = node.showVariable.empty() || number(node.showVariable) != 0;
	bool haveTerm = !node.showVariable.empty();
	for (const Node::Logic& l : node.logic) {
		const float value = number(l.variable);
		const bool equal = value == l.value;
		if (l.op == "or") {
			term = haveTerm ? term || equal : equal;
		} else {
			show = show && term;
			if (l.op == "greater") {
				term = value > l.value;
			} else {
				term = l.op == "not" ? !equal : equal; // and, equal
			}
		}
		haveTerm = true;
	}
	return show && term;
}

// RendDX9.dll draws the HUD twice a frame (0x1002d5d9): first with
// AffectedByEMPShow 0 and UpdateAllEnabled 1 (the communication, game
// info and soldier parts), then with AffectedByEMPShow 1 and
// UpdateAllEnabled 0 (the weapon and vehicle parts, which an EMP
// distorts), resetting AffectedByEMPShow after. Nodes check these in their
// show logic, so each pass draws its own half.
std::vector<HudQuad> HudManager::frame(float seconds)
{
	std::vector<HudQuad> quads;
	m_buttonHits.clear();
	m_listHits.clear();
	m_mouseOverHits.clear();
	// Hidden map / mini-map views (e.g. CustomInfo covering Minimap) take no clicks.
	m_mapHits.clear();
	m_miniMapView.drawn = false;
	m_clock += seconds;
	++m_frameNumber;
	layoutTransformLists();
	for (m_pass = 0; m_pass < 2; ++m_pass) {
		m_numbers["affectedbyempshow"] = static_cast<float>(m_pass);
		m_numbers["updateallenabled"] = static_cast<float>(1 - m_pass);
		for (Node* root : m_roots) {
			draw(*root, 0, 0, 1, nullptr, seconds, quads);
		}
	}
	if (m_mapView.frame != m_frameNumber) {
		m_mapView.drawn = false;
	}
	m_numbers["affectedbyempshow"] = 0;
	// Run after drawing (commands may change the tree); leaves before enters, so moving
	// straight from one item to the next keeps the new item's info, not the reset.
	std::stable_partition(m_hoverChanges.begin(), m_hoverChanges.end(), [](const auto& c) { return !c.second; });
	for (const auto& [node, over] : m_hoverChanges) {
		runCommands(node->buttonCommands, over ? 1 : 2);
	}
	m_hoverChanges.clear();
	// setNodeShowConCmd: the nodes that began or stopped being drawn.
	for (Node* node : m_showCommandNodes) {
		const bool drawn = node->drawnFrame == m_frameNumber;
		if (drawn != node->wasDrawn) {
			node->wasDrawn = drawn;
			runCommands(node->showCommands, drawn ? 1 : 0);
		}
	}
	return quads;
}

void HudManager::runCommands(const std::vector<std::pair<int, std::string>>& commands, int event)
{
	if (!m_run) {
		return;
	}
	for (const auto& [when, command] : commands) {
		if (when == event) {
			m_run(command);
		}
	}
}

// Bf2TransformListNode::render (0x007eba70), for every list each frame
// before drawing: the list's position is its position variables' values
// (when the game has set them) or where it was made, plus its offset; the
// block of its nodes (as tall as their heights and the spacing between
// them, as wide as the widest) is kept on the screen; then each node goes
// to its slot (the node's slot 0xcc, 0x007da5b0 for transform nodes), its
// own setNodeOffset on top. (The exe adds the offset to the position each
// frame; without position variables that would creep, so here the offset
// applies once. Its bounds are the parent's rectangle about the screen's
// centre; with the HUD's roots that is the 800 x 600 screen.)
void HudManager::layoutTransformLists()
{
	for (Node* list : m_transformLists) {
		if (list->listItems.empty()) {
			continue;
		}
		float pos[2] = {static_cast<float>(list->createdAt[0]), static_cast<float>(list->createdAt[1])};
		for (int axis = 0; axis < 2; ++axis) {
			if (!list->listPosVariables[axis].empty()) {
				const auto it = m_numbers.find(lower(list->listPosVariables[axis]));
				if (it != m_numbers.end()) {
					pos[axis] = static_cast<float>(static_cast<int>(it->second)); // the variables are ints
				}
			}
			pos[axis] += static_cast<float>(list->listOffset[axis]);
		}
		float width = 0, height = 0;
		const float spacing = static_cast<float>(list->listSpacing);
		for (const Node* item : list->listItems) {
			width = std::max(width, static_cast<float>(item->w));
			height += static_cast<float>(item->h) + spacing;
		}
		pos[0] = std::max(0.0f, std::min(pos[0], 800 - width));
		pos[1] = std::max(0.0f, std::min(pos[1], 600 - height));
		float y = pos[1];
		for (Node* item : list->listItems) {
			item->x = static_cast<int>(pos[0]) + item->offset[0];
			item->y = static_cast<int>(y) + item->offset[1];
			y += static_cast<float>(item->h) + spacing;
		}
		list->x = static_cast<int>(pos[0]);
		list->y = static_cast<int>(pos[1]);
	}
}

void HudManager::draw(Node& node, float originX, float originY, float alpha, const float* tint, float seconds,
	std::vector<HudQuad>& out)
{
	const bool show = visible(node);
	float& shown = node.shown[m_pass];
	const bool animated = (node.alphaShowEffect || node.moveEffect) && (node.inTime > 0 || node.outTime > 0);
	const bool wasHidden = shown <= 0;
	if (!node.started[m_pass]) {
		node.started[m_pass] = true;
		shown = show ? 1.0f : 0.0f;
	} else if (animated) {
		const float time = show ? node.inTime : node.outTime;
		const float step = time > 0 ? seconds / time : 1.0f;
		shown = std::clamp(shown + (show ? step : -step), 0.0f, 1.0f);
	} else {
		shown = show ? 1.0f : 0.0f;
	}
	if (shown <= 0) {
		node.shownSince[m_pass] = -1;
		return;
	}
	if (wasHidden || node.shownSince[m_pass] < 0) {
		node.shownSince[m_pass] = m_clock;
	}
	// Blinking: off every other interval for its first `times` blinks.
	if (node.blinkTimes > 0 && node.blinkInterval > 0) {
		const float since = m_clock - node.shownSince[m_pass];
		const int phase = static_cast<int>(std::floor(since / node.blinkInterval));
		if (phase < node.blinkTimes * 2 && phase % 2 == 1) {
			return;
		}
	}
	node.drawnFrame = m_frameNumber;
	if (node.alphaShowEffect || !node.moveEffect) {
		alpha *= shown;
	}
	if (!node.alphaVariable.empty()) {
		alpha *= std::clamp(number(node.alphaVariable), 0.0f, 1.0f);
	}
	float color[4] = {node.color[0], node.color[1], node.color[2], node.color[3] * alpha};
	// Colour variables tint the node and the nodes below it (the crosshair
	// parts take their split node's CrossHairColor*).
	if (!node.rgbVariables[0].empty()) {
		for (int i = 0; i < 3; ++i) {
			color[i] = number(node.rgbVariables[i]);
		}
		tint = color;
	} else if (tint) {
		for (int i = 0; i < 3; ++i) {
			color[i] = tint[i];
		}
	}
	float x = originX + static_cast<float>(node.x);
	float y = originY + static_cast<float>(node.y);
	// A position variable sets the coordinate (the crosshair's parts have
	// x 0 and take CrossLeftPos = 399 - length - spread, 0x007be770).
	// (Until the game sets one the node keeps its own.) Its setNodeOffset
	// goes on top (the transform node's +0x2c, 0x007da720: the map menus'
	// markers sit -20 -20 from OrderMenuPosX/Y).
	for (int axis = 0; axis < 2; ++axis) {
		if (!node.posVariables[axis].empty()) {
			const auto it = m_numbers.find(lower(node.posVariables[axis]));
			if (it != m_numbers.end()) {
				// Occupied-node variables are offsets from the node position
				// (0x007e1520), unlike ordinary position variables.
				const float base = (axis == 0 ? originX : originY)
					+ (node.type == kOccupied ? static_cast<float>(axis == 0 ? node.x : node.y) : 0.0f);
				(axis == 0 ? x : y) = base + it->second + static_cast<float>(node.offset[axis]);
			}
		}
	}
	// The move effect's slide, for the node and everything below it.
	float moveX = 0, moveY = 0;
	if (node.moveEffect && shown < 1) {
		moveX = std::cos(node.moveAngle) * node.moveDistance * (1 - shown);
		moveY = std::sin(node.moveAngle) * node.moveDistance * (1 - shown);
		x += moveX;
		y += moveY;
	}
	const size_t first = out.size();
	const float w = static_cast<float>(node.w), h = static_cast<float>(node.h);
	const auto quad = [&](const std::string& texture, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
						  float v1, float rotation) {
		if (texture.empty() || color[3] <= 0) {
			return;
		}
		HudQuad q {kTextureRoot + slashes(texture), x0, y0, x1, y1, u0, v0, u1, v1, {color[0], color[1], color[2], color[3]},
			rotation};
		out.push_back(q);
	};
	const auto fill = [&](const float rgba[4], float x0, float y0, float x1, float y1) {
		if (rgba[3] * alpha > 0 && x1 > x0 && y1 > y0) {
			out.push_back({"Menu/Console/white.dds", x0, y0, x1, y1, 0, 0, 1, 1, {rgba[0], rgba[1], rgba[2], rgba[3] * alpha}, 0});
		}
	};
	switch (node.type) {
	case kPicture: {
		std::string texture = node.textureVariable.empty() ? node.texture : string(node.textureVariable);
		const float rotation = node.rotation + (node.rotateVariable.empty() ? 0 : number(node.rotateVariable));
		const size_t at = out.size();
		if (texture.empty()) {
			// A picture without a texture (0x007c6580 leaves its texture
			// null and 0x007c67b0 still draws the quad) is a fill in its
			// colour: the commander screen's black side borders, the
			// unlock and customise backgrounds.
			const float fillColor[4] = {color[0], color[1], color[2], node.color[3]}; // fill() applies the alpha
			fill(fillColor, x, y, x + w, y + h);
			if (out.size() > at) {
				out.back().rotation = rotation;
			}
		} else {
			quad(texture, x, y, x + w, y + h, 0, 0, 1, 1, rotation);
		}
		if (node.centerSet && out.size() > at) {
			// The point is kept as given (slot 0xe0, 0x007c6750) and replaces
			// the centre; the shipped scripts' "0 0" (the hit indicator round
			// the crosshair, the gunships' horizon bar) is the screen's
			// centre, the HUD's quads being placed about it.
			out.back().pivotSet = true;
			out.back().pivot[0] = 400 + static_cast<float>(node.center[0]);
			out.back().pivot[1] = 300 + static_cast<float>(node.center[1]);
		}
		const int* b = node.pictureBorder;
		fill(node.pictureBorderColor, x, y, x + w, y + static_cast<float>(b[1]));
		fill(node.pictureBorderColor, x, y + h - static_cast<float>(b[3]), x + w, y + h);
		fill(node.pictureBorderColor, x, y + static_cast<float>(b[1]), x + static_cast<float>(b[0]), y + h - static_cast<float>(b[3]));
		fill(node.pictureBorderColor, x + w - static_cast<float>(b[2]), y + static_cast<float>(b[1]), x + w,
			y + h - static_cast<float>(b[3]));
		break;
	}
	case kButton: {
		const float ax = node.mouseArea ? x + static_cast<float>(node.area[0]) : x;
		const float ay = node.mouseArea ? y + static_cast<float>(node.area[1]) : y;
		const float aw = node.mouseArea ? static_cast<float>(node.area[2]) : w;
		const float ah = node.mouseArea ? static_cast<float>(node.area[3]) : h;
		const bool over = m_pointer[0] >= ax && m_pointer[0] <= ax + aw && m_pointer[1] >= ay && m_pointer[1] <= ay + ah;
		const std::string& normal = node.buttonTextures[1].empty() ? node.buttonTextures[0] : node.buttonTextures[1];
		quad(over && !node.buttonTextures[2].empty() ? node.buttonTextures[2] : normal, x, y, x + w, y + h, 0, 0, 1, 1, 0);
		// Bf2ButtonNode's mouse move (0x007e9ab0): entering the area runs
		// event 1 once, leaving it event 2 once (the kit screen's item info).
		if (over != node.pointerOver) {
			node.pointerOver = over;
			m_hoverChanges.emplace_back(&node, over);
		}
		// The node's fade, not its colour: shipped buttons such as the
		// commander's Resign are drawn transparent (alpha 0) over a picture.
		if ((!node.buttonCommands.empty() || !node.altCommands.empty()) && alpha > 0) {
			m_buttonHits.push_back({ax, ay, ax + aw, ay + ah, &node});
		}
		break;
	}
	case kMouseOver:
		// (Once a frame: a node outside the EMP logic is in both passes.)
		if (!node.mouseOverCommands.empty() && node.drawnFrame != node.mouseOverFrame) {
			node.mouseOverFrame = node.drawnFrame;
			m_mouseOverHits.push_back({x, y, x + w, y + h, &node});
		}
		break;
	case kBar: {
		const size_t barFirst = out.size();
		// A round bar is drawn in its texture's own colours: the ability ring is authored
		// "setNodeColor 0 0 0 1" over an orange gradient, yet the retail ring shows transparent
		// with an orange fill (user's retail capture). The mask state that spares the RGB
		// (RendDX9 ops 0x500/0x402/0x203) is not decoded, so this follows the capture, not the shader.
		if (node.barRound != 0 && node.rgbVariables[0].empty() && !tint) {
			color[0] = color[1] = color[2] = 1;
		}
		quad(node.barTextures[0], x, y, x + w, y + h, 0, 0, 1, 1, 0);
		float value = node.valueVariable.empty() ? 0 : number(node.valueVariable);
		if (node.spanMax != node.spanMin) {
			value = (value - node.spanMin) / (node.spanMax - node.spanMin);
		}
		value = std::clamp(node.inverse ? 1 - value : value, 0.0f, 1.0f);
		const float sweepValue = value; // the wedge takes the unsnapped value (0x007eb2c0 -> 0x007eafc0)
		// The border (top, bottom, left, right): the fill takes the inner
		// rectangle, filling it along the bar (the conquest screens' point
		// bars split one node, "0 0 17 76" from the right and "0 0 77 15"
		// from the left, 152 wide).
		const float bx0 = x + static_cast<float>(node.border[2]), bx1 = x + w - static_cast<float>(node.border[3]);
		const float by0 = y + static_cast<float>(node.border[0]), by1 = y + h - static_cast<float>(node.border[1]);
		// Snap is in HUD pixels (0x007eb3b7..0x007eb676): the empty length
		// len (1 - value) / snap is floored filling up or from the right and
		// ceiled filling down or from the left (snapDir swaps), times snap;
		// at value 0 the whole bar is empty. The 105-pixel snap-4 bars move
		// in 4-pixel steps, not quarters.
		if (node.snap > 0) {
			const float len = node.barType == 0 || node.barType == 1 ? by1 - by0 : bx1 - bx0;
			if (len > 0) {
				float empty = std::trunc(len);
				if (value > 0) {
					const float cells = len * (1 - value) / static_cast<float>(node.snap);
					const bool ceiled = (node.barType == 1 || node.barType >= 3) != node.barSnapDir;
					empty = (ceiled ? std::ceil(cells) : std::floor(cells)) * static_cast<float>(node.snap);
				}
				value = std::max(0.0f, len - empty) / len;
			}
		}
		const float u0 = w > 0 ? (bx0 - x) / w : 0, u1 = w > 0 ? (bx1 - x) / w : 1;
		const float v0 = h > 0 ? (by0 - y) / h : 0, v1 = h > 0 ? (by1 - y) / h : 1;
		if (value > 0 && bx1 > bx0 && by1 > by0) {
			const float fx = (bx1 - bx0) * value, fy = (by1 - by0) * value;
			const float fu = (u1 - u0) * value, fv = (v1 - v0) * value;
			switch (node.barType) {
			case 0: // filling upwards
				quad(node.barTextures[1], bx0, by1 - fy, bx1, by1, u0, v1 - fv, u1, v1, 0);
				break;
			case 1: // downwards
				quad(node.barTextures[1], bx0, by0, bx1, by0 + fy, u0, v0, u1, v0 + fv, 0);
				break;
			case 2: // from the right
				quad(node.barTextures[1], bx1 - fx, by0, bx1, by1, u1 - fu, v0, u1, v1, 0);
				break;
			default: // from the left
				quad(node.barTextures[1], bx0, by0, bx0 + fx, by1, u0, v0, u0 + fu, v1, 0);
				break;
			}
		}
		// setBarNodeRound (slot 0x120 0x007e9380, mode at +0x9c): the render
		// calls 0x007eafc0 with the value; it builds a fan about the node's
		// middle from straight up through angle 2 pi * value (corners at
		// 7/4, 5/4, 3/4, 1/4 pi, 0.95 box) and draws it into the node's mask;
		// the background and the (linearly clipped) fill both follow.
		// Clockwise-from-up is inferred from the y flip of 0x007eae30.
		if (node.barRound != 0 && sweepValue > 0) {
			for (size_t i = barFirst; i < out.size(); ++i) {
				out[i].sweep = sweepValue * 6.2831853f;
				out[i].sweepAbout = true;
				out[i].sweepCentre[0] = x + w * 0.5f;
				out[i].sweepCentre[1] = y + h * 0.5f;
			}
		}
		break;
	}
	case kText:
		drawText(node, x, y, color, out);
		break;
	case kEdit: {
		// The text typed so far and the caret while it has the keys.
		const auto it = m_editText.find(node.editData);
		std::string text = it == m_editText.end() ? std::string() : it->second;
		if (m_editFocus == node.editData) {
			text += '_';
		}
		drawString(node.font, text, x, y, static_cast<float>(node.w), 0, color, out);
		break;
	}
	case kList:
		drawList(node, x, y, color, out);
		break;
	case kMap:
		drawMap(node, alpha, seconds, out);
		break;
	case kMiniMap:
		drawMiniMap(x, y, static_cast<float>(w), static_cast<float>(h), alpha, out);
		break;
	case kCompass:
		drawCompass(node, x, y, color, out);
		break;
	case kObjectMarker:
		drawMarkers(node, x, y, color, out);
		break;
	case kOccupied: {
		// BfOccupiedVehicleNode (0x007e1520): its seat's state in the data
		// (0x007e14d0: below 1 none, above 7 the squad's) picks the texture
		// the data loaded (0x007e1620), drawn at the position variables
		// over the parent, the node's size.
		static const char* const kSeatTextures[8] = {"",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionPlayerGreen.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionPlayerBlue.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionPlayerRed.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionEmpty.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionTeamBlue.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionTeamRed.tga",
			"Ingame/Vehicles/Icons/Hud/Positions/vehiclePositionSquad.tga"};
		const auto states = m_occupiedStates.find(node.occupiedData);
		int state = 0;
		if (states != m_occupiedStates.end() && node.occupiedSeat >= 0
			&& static_cast<size_t>(node.occupiedSeat) < states->second.size()) {
			state = std::clamp(states->second[static_cast<size_t>(node.occupiedSeat)], 0, 7);
		}
		quad(kSeatTextures[state], x, y, x + static_cast<float>(node.occupiedWidth),
			y + static_cast<float>(node.occupiedHeight), 0, 0, 1, 1, 0);
		break;
	}
	default:
		break;
	}
	// Splits pass their origin on; positioned nodes give their own (every
	// other kind: the commander screen's tab pictures place their buttons,
	// labels and lists, e.g. CommanderToolsTabSelected at 3,519 with its
	// button at 0,0).
	const bool positioned = node.type != kSplit || node.parent == nullptr;
	const size_t parentStart = m_parentStart;
	m_parentStart = out.size();
	for (Node* child : node.children) {
		draw(*child, positioned ? x : originX + moveX, positioned ? y : originY + moveY, alpha, tint, seconds, out);
	}
	m_parentStart = parentStart;
	if (node.blend[0] != 0 || node.blend[1] != 0) {
		for (size_t i = first; i < out.size(); ++i) {
			if (out[i].blend[0] == 0 && out[i].blend[1] == 0) {
				out[i].blend[0] = node.blend[0];
				out[i].blend[1] = node.blend[1];
			}
		}
	}
}

void HudManager::drawText(const Node& node, float x, float y, const float color[4], std::vector<HudQuad>& out)
{
	std::string text = node.textVariable.empty() ? node.text : string(node.textVariable);
	if (m_localize && !text.empty()) {
		text = m_localize(text);
	}
	if (node.truncate && !node.font.empty()) {
		// setTruncate: the text cut where it leaves the node.
		if (const HudFont* f = font(node.font)) {
			while (!text.empty() && f->width(text) > static_cast<float>(node.w)) {
				// The last whole character (a UTF-8 sequence's continuation
				// bytes, then its lead).
				while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xc0) == 0x80) {
					text.pop_back();
				}
				if (!text.empty()) {
					text.pop_back();
				}
			}
		}
	}
	// The node's lines (the drawers split at '\n'; style 2 also wraps a
	// word that would cross the node's right edge onto the next line,
	// 0x007ec480, and stops below the node's bottom) and the drawString
	// alignment each takes (0 left, 1 right, 2 centre).
	const HudFont* f = node.font.empty() ? nullptr : font(node.font);
	const int align = node.alignment == 0 ? 2 : node.alignment == 1 ? 1 : 0;
	const float width = static_cast<float>(node.w);
	if (text.find_first_of("\n\r") == std::string::npos
		&& (node.alignment != 2 || !f || width <= 0 || f->width(text) <= width)) {
		// One line (most nodes, each frame): no splitting.
		if (!node.outlineFont.empty()) {
			const float shade[4] = {0, 0, 0, color[3]};
			drawString(node.outlineFont, text, x + node.outlineOffset[0], y + node.outlineOffset[1], width, align, shade, out);
		}
		drawString(node.font, text, x, y, width, align, color, out);
		return;
	}
	std::vector<std::string> lines;
	std::string line;
	for (size_t i = 0; i <= text.size(); ++i) {
		const char c = i < text.size() ? text[i] : '\n';
		if (c == '\n') {
			lines.push_back(line);
			line.clear();
			continue;
		}
		if (c == '\r') {
			continue;
		}
		if (c == ' ' && node.alignment == 2 && f && width > 0 && !line.empty()) {
			// The next word: does it still fit after this space?
			size_t end = text.find_first_of(" \n", i + 1);
			end = end == std::string::npos ? text.size() : end;
			if (f->width(line + text.substr(i, end - i)) > width) {
				lines.push_back(line);
				line.clear();
				continue;
			}
		}
		line += c;
	}
	const float lineHeight = f && f->lineHeight > 0 ? f->lineHeight : 0;
	for (size_t i = 0; i < lines.size(); ++i) {
		const float ly = y + lineHeight * static_cast<float>(i);
		if (i > 0 && (lineHeight <= 0 || ly >= y + static_cast<float>(node.h))) {
			break;
		}
		if (!node.outlineFont.empty()) {
			// setTextNodeOutLine: the outline font's glyphs beneath, moved by
			// the outline offset, in the text's alpha (black).
			const float shade[4] = {0, 0, 0, color[3]};
			drawString(node.outlineFont, lines[i], x + node.outlineOffset[0], ly + node.outlineOffset[1], width, align, shade, out);
		}
		drawString(node.font, lines[i], x, ly, width, align, color, out);
	}
}

void HudManager::drawString(const std::string& fontPath, const std::string& text, float x, float y, float width,
	int alignment, const float color[4], std::vector<HudQuad>& out)
{
	if (text.empty() || fontPath.empty() || color[3] <= 0) {
		return;
	}
	const HudFont* f = font(fontPath);
	if (!f) {
		return;
	}
	const float textWidth = f->width(text);
	float pen = x;
	if (alignment == 1) {
		pen = x + width - textWidth;
	} else if (alignment == 2) {
		pen = x + (width - textWidth) * 0.5f;
	}
	const float tw = static_cast<float>(std::max(f->textureWidth, 1));
	const float th = static_cast<float>(std::max(f->textureHeight, 1));
	uint32_t previous = 0;
	for (size_t at = 0; at < text.size();) {
		const uint32_t c = nextCode(text, at);
		const Glyph* g = f->glyph(c);
		if (!g) {
			continue;
		}
		pen += f->kern(previous, c);
		previous = c;
		const float gx = std::round(pen + g->before);
		const float gy = y + static_cast<float>(g->top);
		if (g->x1 > g->x0 && g->y1 > g->y0) {
			HudQuad q {f->name + ".dds", gx, gy, gx + static_cast<float>(g->x1 - g->x0), gy + static_cast<float>(g->y1 - g->y0),
				static_cast<float>(g->x0) / tw, static_cast<float>(g->y0) / th, static_cast<float>(g->x1) / tw,
				static_cast<float>(g->y1) / th, {color[0], color[1], color[2], color[3]}, 0};
			out.push_back(q);
		}
		pen += g->advance();
	}
}

namespace {

// Clips a quad to a rectangle as the exe's clip rectangle does (0x0077af80
// keeps the clip with the quad): an unrotated quad is cut, its texture
// coordinates with it; a rotated one carries the rectangle for the
// renderer. False when nothing is left.
bool clipTo(HudQuad& q, float x0, float y0, float x1, float y1)
{
	if (q.rotation != 0) {
		q.clipped = true;
		q.clip[0] = x0;
		q.clip[1] = y0;
		q.clip[2] = x1;
		q.clip[3] = y1;
		return true;
	}
	const float w = q.x1 - q.x0, h = q.y1 - q.y0;
	if (w <= 0 || h <= 0) {
		return false;
	}
	const float du = (q.u1 - q.u0) / w, dv = (q.v1 - q.v0) / h;
	if (q.x0 < x0) {
		q.u0 += (x0 - q.x0) * du;
		q.x0 = x0;
	}
	if (q.x1 > x1) {
		q.u1 -= (q.x1 - x1) * du;
		q.x1 = x1;
	}
	if (q.y0 < y0) {
		q.v0 += (y0 - q.y0) * dv;
		q.y0 = y0;
	}
	if (q.y1 > y1) {
		q.v1 -= (q.y1 - y1) * dv;
		q.y1 = y1;
	}
	return q.x1 > q.x0 && q.y1 > q.y0;
}

} // namespace

// Bf2CompassNode::render (0x007e9560). The strip texture (its size set by
// setCompassNodeTextureSize) is placed at the node's corner and slid back
// by c pixels, then cut to the node:
//   c = floor(value / 360 * (strip length - border) + offset)
// along y for direction 0 (the border's second value) and along x for
// direction 3 (its fourth). The exe's value is in radians and scaled by
// 57.29578 (0x00a0d138); our variables are degrees, the same product.
// Snapping nodes (the weapon HUDs' movement arrows) stop the strip where
// it would leave the node less the snap offsets and swap in the snap
// textures; tilted ones (setCompassNodeTiltValues 2|3 n) also slide
// sideways by c / strip height * n. Wrapping nodes (the map's compass)
// draw a second copy a period (strip length - border) to the side when
// the first leaves a gap.
void HudManager::drawCompass(const Node& node, float x, float y, const float color[4], std::vector<HudQuad>& out)
{
	if (color[3] <= 0) {
		return;
	}
	const float w = static_cast<float>(node.w), h = static_cast<float>(node.h);
	const float texW = node.compassTextureSize[0], texH = node.compassTextureSize[1];
	float value = node.compassVariable.empty() ? 0.0f : number(node.compassVariable);
	if (node.compassWrap) {
		// A heading, as the exe keeps them: in [-180, 180) (0x0078fc80
		// wraps the map angle by 2pi * (a / 2pi - floor(a / 2pi + 0.5))).
		value -= 360.0f * std::floor(value / 360.0f + 0.5f);
	}
	const float offset = static_cast<float>(node.compassOffset);
	std::string texture = node.compassTexture;
	float texX = x, texY = y, clipX = x;
	int c = 0;
	if (node.compassDirection == 0) {
		c = static_cast<int>(std::floor(value / 360.0f * (texH - static_cast<float>(node.border[1])) + offset));
		if (node.compassSnap) {
			const int o = node.compassOffset;
			if (static_cast<float>(c - o) > h - static_cast<float>(node.compassSnapOffset[1])) {
				c = static_cast<int>(std::floor(h - static_cast<float>(node.compassSnapOffset[1]) + offset));
				if (!node.compassSnapTextures[0].empty()) {
					texture = node.compassSnapTextures[0];
				}
			} else if (static_cast<float>(o - c) > h - static_cast<float>(node.compassSnapOffset[0])) {
				c = static_cast<int>(std::floor(offset - (h - static_cast<float>(node.compassSnapOffset[0]))));
				if (!node.compassSnapTextures[1].empty()) {
					texture = node.compassSnapTextures[1];
				}
			}
		}
		texY -= static_cast<float>(c);
	} else if (node.compassDirection == 3) {
		c = static_cast<int>(std::floor(value / 360.0f * (texW - static_cast<float>(node.border[3])) + offset));
		if (node.compassSnap) {
			const int o = node.compassOffset;
			const float high = w * 0.5f - static_cast<float>(node.compassSnapOffset[2]);
			const float low = w * 0.5f - static_cast<float>(node.compassSnapOffset[3]);
			if (static_cast<float>(c - o) > high) {
				c = static_cast<int>(std::floor(offset + high));
				if (!node.compassSnapTextures[0].empty()) {
					texture = node.compassSnapTextures[0];
				}
			} else if (static_cast<float>(o - c) > low) {
				c = static_cast<int>(std::floor(offset - low));
				if (!node.compassSnapTextures[1].empty()) {
					texture = node.compassSnapTextures[1];
				}
			}
		}
		texX -= static_cast<float>(c);
	}
	if (node.compassTilt > 0 && texH != 0 && (node.compassTiltMode == 2 || node.compassTiltMode == 3)) {
		const float tilt = static_cast<float>(c) / texH * node.compassTilt;
		const float shift = node.compassTiltMode == 2 ? -tilt : tilt;
		texX += shift;
		clipX += shift;
	}
	const auto place = [&](float at) {
		if (texture.empty()) {
			return;
		}
		HudQuad q {kTextureRoot + slashes(texture), at, texY, at + texW, texY + texH, 0, 0, 1, 1,
			{color[0], color[1], color[2], color[3]}, 0};
		if (clipTo(q, clipX, y, clipX + w, y + h)) {
			out.push_back(q);
		}
	};
	place(texX);
	if (node.compassWrap) {
		const float period = texW - static_cast<float>(node.border[3]);
		const float fc = static_cast<float>(c);
		if (c < 0 && offset - period * 0.5f <= fc) {
			place(texX - period);
		} else if (period - w < fc && fc < period - (period * 0.5f - offset)) {
			place(texX + period);
		}
	}
}

// Bf2ObjectMarkerNode (update 0x007e6880): the targets (0x007e6520, here
// from the game through setMarkerSource), each drawn with the texture and
// size of its state centred on its point (0x007e5a10 -> 0x007e5060), at
// most setObjectMarkerNodeObjects of them; with lock text on, the n-th
// target's label node goes to the point plus half the marker's size plus
// the label offset, rounded up, and the HUD variables <prefix><n>String
// (its distance, whole metres rounded up) and <prefix><n>Show (1) are set
// for it and <prefix><n>Show cleared for the rest of the 20 (0x007e56e0).
void HudManager::drawMarkers(Node& node, float x, float y, const float color[4], std::vector<HudQuad>& out)
{
	std::vector<MarkerTarget> targets;
	if (m_markerSource && color[3] > 0) {
		MarkerQuery query;
		query.lockOnType = node.lockOnType;
		query.weapon = node.markerWeapon;
		query.maxObjects = node.markerObjects;
		query.rangeCheck = node.markerRange;
		query.x0 = x;
		query.y0 = y;
		query.x1 = x + static_cast<float>(node.w);
		query.y1 = y + static_cast<float>(node.h);
		targets = m_markerSource(query);
	}
	if (node.markerObjects > 0 && targets.size() > static_cast<size_t>(node.markerObjects)) {
		targets.resize(static_cast<size_t>(node.markerObjects));
	}
	for (size_t i = 0; i < targets.size(); ++i) {
		const MarkerTarget& t = targets[i];
		const int state = std::clamp(t.state, 0, 3);
		const std::string& texture = node.markerTextures[state].empty() ? node.markerTextures[0] : node.markerTextures[state];
		const float* size = node.markerSizes[state][0] > 0 ? node.markerSizes[state] : node.markerSizes[0];
		if (!texture.empty() && size[0] > 0) {
			out.push_back({kTextureRoot + slashes(texture), t.x - size[0] * 0.5f, t.y - size[1] * 0.5f, t.x + size[0] * 0.5f,
				t.y + size[1] * 0.5f, 0, 0, 1, 1, {color[0], color[1], color[2], color[3]}, 0});
		}
		if (node.lockText && i < node.lockTextNodes.size()) {
			Node* label = node.lockTextNodes[i];
			label->x = static_cast<int>(std::ceil(t.x + size[0] * 0.5f + node.lockTextOffset[0]));
			label->y = static_cast<int>(std::ceil(t.y + size[1] * 0.5f + node.lockTextOffset[1]));
		}
		if (node.lockText) {
			const std::string n = node.lockTextPrefix + std::to_string(i);
			setString(n + "String", std::to_string(static_cast<int>(std::ceil(t.distance))));
			set(n + "Show", 1);
		}
	}
	if (node.lockText) {
		for (size_t i = targets.size(); i < 20; ++i) {
			set(node.lockTextPrefix + std::to_string(i) + "Show", 0);
		}
	}
}

bool HudManager::pointerQuad(Pointer kind, HudQuad& quad) const
{
	const std::string& texture = m_pointerTextures[static_cast<int>(kind)];
	if (texture.empty() || m_pointer[0] < 0 || m_pointer[1] < 0) {
		return false;
	}
	const float w = m_pointerSize[0], h = m_pointerSize[1];
	quad = {kTextureRoot + slashes(texture), m_pointer[0] - w * 0.5f, m_pointer[1] - h * 0.5f, m_pointer[0] + w * 0.5f,
		m_pointer[1] + h * 0.5f, 0, 0, 1, 1, {1, 1, 1, 1}, 0};
	return true;
}

bool HudManager::dragQuad(HudQuad& quad) const
{
	if (m_dragPicture.empty() || m_pointer[0] < 0 || m_pointer[1] < 0) {
		return false;
	}
	const float w = m_dragSize[0], h = m_dragSize[1];
	quad = {kTextureRoot + slashes(m_dragPicture), m_pointer[0] - w * 0.5f, m_pointer[1] - h * 0.5f, m_pointer[0] + w * 0.5f,
		m_pointer[1] + h * 0.5f, 0, 0, 1, 1, {1, 1, 1, 1}, 0};
	return true;
}

void HudManager::togglePaintKit(int kit)
{
	if (kit >= 0 && kit < 8) {
		m_paintKits ^= 1u << kit;
	}
}

void HudManager::togglePaintVehicle(int kind)
{
	if (kind >= 0 && kind < 32) {
		m_paintVehicles ^= 1u << kind;
	}
}

void HudManager::paintAllKits() { m_paintKits = m_paintKits == 0xff ? 0 : 0xff; }
void HudManager::paintAllVehicles() { m_paintVehicles = m_paintVehicles == 0xffffffff ? 0 : 0xffffffff; }

void HudManager::setList(int data, std::vector<std::vector<std::string>> rows) { m_lists[data] = std::move(rows); }

std::string HudManager::listCell(int data, int row, int column) const
{
	const auto it = m_lists.find(data);
	if (it == m_lists.end() || row < 0 || row >= static_cast<int>(it->second.size()) || column < 0) {
		return {};
	}
	const auto& cells = it->second[static_cast<size_t>(row)];
	return column < static_cast<int>(cells.size()) ? cells[static_cast<size_t>(column)] : std::string();
}

void HudManager::setListColumns(int data, std::vector<ListColumn> columns) { m_listColumns[data] = std::move(columns); }

void HudManager::setListTextColor(int data, float r, float g, float b, float a) { m_listTextColors[data] = {r, g, b, a}; }

// Bf2NewListBoxNode::render (0x007de7d0), in order:
//  - the background (setListNodeBackgroundColor) over the whole node;
//  - with a border (setListNodeBorder top bottom left right), the border
//    colour's four bands: the top band across, the right one below it,
//    the bottom one up to the right band and the left one below the top;
//  - the rows, from top + row spacing down, a row height plus the row
//    spacing apart, while a row fits above the bottom border. The selected
//    row (selectable lists) gets the select colour across the node less
//    the side borders. Each cell's text goes at its column (left; centred
//    or right-aligned in the column, which ends at the next column or the
//    right border, 6 pixels in, 0x007dd800), centred in the row by its
//    glyphs' extent; the text stops at the glyph that leaves the column.
//    (Columns don't stop at the next column: that takes a flag of the
//    list data, 0x22, the game's lists don't set.)
//    "§n" (n 0..3) switches the font, "|c" toggles the highlight colour
//    (0.996, 0.639, 0.169). Outlined lists draw each glyph eight times one
//    pixel around in (0.15, 0.15, 0.15) first, and glyphs advance a pixel
//    more instead of their space before;
//  - with more rows than fit and a scroll bar (setListNodeScrollbar width
//    margin), the bar's track down the right inside the borders and its
//    thumb (the shown share of the track, at least 4 pixels).
void HudManager::drawList(const Node& node, float x, float y, const float color[4], std::vector<HudQuad>& out)
{
	const float w = static_cast<float>(node.w), h = static_cast<float>(node.h);
	const float top = static_cast<float>(node.listBorder[0]), bottom = static_cast<float>(node.listBorder[1]);
	const float left = static_cast<float>(node.listBorder[2]), right = static_cast<float>(node.listBorder[3]);
	const auto fill = [&](const float rgba[4], float x0, float y0, float x1, float y1) {
		if (rgba[3] * color[3] > 0 && x1 > x0 && y1 > y0) {
			out.push_back({"Menu/Console/white.dds", x0, y0, x1, y1, 0, 0, 1, 1,
				{rgba[0], rgba[1], rgba[2], rgba[3] * color[3]}, 0});
		}
	};
	// The header band (the background and the border above the rows) goes
	// beneath the nodes drawn before the list under the same parent: the
	// scoreboard's column headers are in a split node made before it.
	const size_t band = out.size();
	fill(node.listBackground, x, y, x + w, y + top);
	if (node.listBordered && node.listBorderColor[3] > 0) {
		fill(node.listBorderColor, x, y, x + w, y + top);
	}
	std::vector<HudQuad> header(out.begin() + static_cast<std::ptrdiff_t>(band), out.end());
	out.resize(band);
	out.insert(out.begin() + static_cast<std::ptrdiff_t>(std::min(m_parentStart, out.size())), header.begin(), header.end());
	fill(node.listBackground, x, y + top, x + w, y + h);
	if (node.listBordered && node.listBorderColor[3] > 0) {
		fill(node.listBorderColor, x + w - right, y + top, x + w, y + h);
		fill(node.listBorderColor, x, y + h - bottom, x + w - right, y + h);
		fill(node.listBorderColor, x, y + top, x + left, y + h);
	}
	const auto rowsIt = m_lists.find(node.listData);
	const auto columnsIt = m_listColumns.find(node.listData);
	if (rowsIt == m_lists.end() || columnsIt == m_listColumns.end()) {
		return;
	}
	const std::vector<std::vector<std::string>>& rows = rowsIt->second;
	const std::vector<ListColumn>& columns = columnsIt->second;
	float textColor[4] = {0, 0, 0, 1};
	if (const auto c = m_listTextColors.find(node.listData); c != m_listTextColors.end()) {
		std::copy(c->second.begin(), c->second.end(), textColor);
	}
	const auto selection = m_listSelection.find(node.listData);
	const int selected = selection == m_listSelection.end() ? -1 : selection->second;
	const bool scrollbar = node.scrollbarWidth > 0;
	// Where a column's text may go (0x007dd800): its x plus its width when
	// it has one, else the node's width less the right border; kept 6
	// pixels in from that edge (or clear of the scroll bar).
	const auto columnEnd = [&](size_t i) {
		const float inner = w - (node.listBordered ? right : 0);
		float end = inner;
		if (columns[i].width > 0 && columns[i].width < end) {
			end = columns[i].width + columns[i].x;
		}
		const float keep = scrollbar ? std::floor(node.scrollbarMargin + node.scrollbarWidth) : 6.0f;
		if (inner - keep < end) {
			end -= keep;
		}
		return end;
	};
	int shown = 0;
	float rowY = y + top + node.rowSpacing;
	const float lastRow = y + h - bottom - node.rowHeight;
	for (size_t r = 0; r < rows.size() && rowY <= lastRow; ++r, ++shown) {
		if (!node.listCommands.empty() && color[3] > 0) {
			ListHit hit {x + left, rowY, x + w - right, rowY + node.rowHeight, &node, static_cast<int>(r), {}};
			for (const ListColumn& column : columns) {
				hit.columns.push_back(x + column.x);
			}
			m_listHits.push_back(std::move(hit));
		}
		if (node.listSelectable && static_cast<int>(r) == selected) {
			fill(node.listSelectColor, x + left, rowY, x + w - right, rowY + node.rowHeight);
		} else if (const auto back = m_listRowBackgrounds.find(node.listData);
				   back != m_listRowBackgrounds.end() && r < back->second.size()) {
			fill(back->second[r].data(), x + left, rowY, x + w - right, rowY + node.rowHeight);
		}
		const auto rowColors = m_listRowColors.find(node.listData);
		const bool ownColor = rowColors != m_listRowColors.end() && r < rowColors->second.size();
		const auto cells = m_listCells.find(node.listData);
		const std::vector<ListCell>* rowCells = cells != m_listCells.end() && r < cells->second.size() ? &cells->second[r] : nullptr;
		for (size_t i = 0; i < rows[r].size() && i < columns.size(); ++i) {
			if (rowCells && i < rowCells->size()) {
				const ListCell& cell = (*rowCells)[i];
				const float* own = cell.color[0] >= 0 ? cell.color.data() : nullptr;
				if (cell.iconWidth > 0) {
					// A picture cell (0x007dfb8d): the column's x plus its offset,
					// centred in the row; white unless it has a colour.
					if (!rows[r][i].empty()) {
						const float ix = x + columns[i].x + cell.offset;
						const float iy = std::floor(rowY + (node.rowHeight - cell.iconHeight) * 0.5f);
						out.push_back({kTextureRoot + slashes(rows[r][i]), ix, iy, ix + cell.iconWidth, iy + cell.iconHeight, 0, 0, 1,
							1, {own ? own[0] : 1.0f, own ? own[1] : 1.0f, own ? own[2] : 1.0f, (own ? own[3] : 1.0f) * color[3]}, 0});
					}
					continue;
				}
				ListColumn placed = columns[i];
				placed.x += cell.offset;
				if (cell.alignment >= 0) {
					placed.alignment = cell.alignment;
				}
				drawCell(node, rows[r][i], x, rowY, placed, columnEnd(i),
					own ? own : ownColor ? rowColors->second[r].data() : textColor, color[3], out);
				continue;
			}
			if (columns[i].iconSize > 0) {
				if (!rows[r][i].empty()) {
					const float size = columns[i].iconSize;
					const float iy = std::floor(rowY + (node.rowHeight - size) * 0.5f);
					const float ix = x + columns[i].x;
					const float* tint = columns[i].iconColor[0] >= 0 ? columns[i].iconColor.data()
						: ownColor                               ? rowColors->second[r].data()
																 : nullptr;
					out.push_back({kTextureRoot + slashes(rows[r][i]), ix, iy, ix + size, iy + size, 0, 0, 1, 1,
						{tint ? tint[0] : 1.0f, tint ? tint[1] : 1.0f, tint ? tint[2] : 1.0f, color[3]}, 0});
				}
				continue;
			}
			drawCell(node, rows[r][i], x, rowY, columns[i], columnEnd(i), ownColor ? rowColors->second[r].data() : textColor,
				color[3], out);
		}
		rowY += node.rowHeight + node.rowSpacing;
	}
	const int total = static_cast<int>(rows.size());
	if (scrollbar && shown < total && total > 0) {
		const float track = h - (top + bottom);
		float thumb = static_cast<float>(shown) / static_cast<float>(total) * (track - 2 * (node.rowHeight + node.rowSpacing));
		thumb = std::max(thumb, 4.0f);
		const float barX = x + w - (node.scrollbarMargin + node.scrollbarWidth);
		fill(node.listScrollbarBackground, barX, y + top, barX + node.scrollbarWidth, y + top + track);
		const float thumbY = y + top; // the first row shown is the first row: the thumb starts at the top
		fill(node.listScrollbarColor, barX, thumbY, barX + node.scrollbarWidth, thumbY + thumb);
	}
}

// One cell's text (0x007de7d0's glyph loops).
void HudManager::drawCell(const Node& node, const std::string& text, float x, float rowY, const ListColumn& column,
	float columnEnd, const float textColor[4], float alpha, std::vector<HudQuad>& out)
{
	const auto fontAt = [&](int index) -> const HudFont* {
		const std::string& path = node.listFonts[index].empty() ? node.listFonts[0] : node.listFonts[index];
		return path.empty() ? nullptr : font(path);
	};
	// The glyphs as drawn: font switches and colour toggles taken out,
	// measured until one leaves the column (0x007dd9a0: the column's room).
	struct Placed {
		const HudFont* font;
		const Glyph* glyph;
		bool highlight;
	};
	std::vector<Placed> glyphs;
	int fontIndex = 0;
	bool highlight = false;
	float width = 0, minTop = 10, maxBottom = 0;
	const float room = columnEnd - column.x;
	for (size_t i = 0; i < text.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(text[i]);
		// "§" (0xa7, or UTF-8's 0xc2 0xa7) and a digit 0..3.
		size_t digit = i + 1;
		if (c == 0xc2 && digit < text.size() && static_cast<unsigned char>(text[digit]) == 0xa7) {
			++digit;
		}
		if ((c == 0xa7 || (c == 0xc2 && digit == i + 2)) && digit < text.size() && text[digit] >= '0' && text[digit] <= '3') {
			fontIndex = text[digit] - '0';
			i = digit;
			continue;
		}
		if (c == '|' && i + 1 < text.size() && (text[i + 1] == 'c' || text[i + 1] == 'C')) {
			// The strings' "|C1001": retail skips 6 (0x007dff79); bare "|c" is native's own row mark.
			const bool code = i + 6 <= text.size() && std::all_of(text.begin() + i + 2, text.begin() + i + 6, [](char d) { return d >= '0' && d <= '9'; });
			highlight = !highlight;
			i += code ? 5 : 1;
			continue;
		}
		const HudFont* f = fontAt(fontIndex);
		const Glyph* g = f ? f->glyph(c) : nullptr;
		if (!g) {
			continue;
		}
		glyphs.push_back({f, g, highlight});
		width += node.listOutline ? g->width + g->after + 1 : g->advance();
		minTop = std::min(minTop, static_cast<float>(g->top));
		maxBottom = std::max(maxBottom, static_cast<float>(g->top + (g->y1 - g->y0)));
		if (room < width) {
			break;
		}
	}
	if (glyphs.empty() || alpha <= 0) {
		return;
	}
	float pen = x + column.x;
	if (column.alignment == 2) {
		pen = x + column.x + (columnEnd - column.x) * 0.5f - width * 0.5f;
	} else if (column.alignment == 1) {
		pen = x + columnEnd - width;
	}
	// Measured with the outline's one pixel instead of the space before;
	// drawn with both (as the exe does).
	pen = std::floor(pen);
	// Centred in the row by the glyphs' extent (the cell's vertical
	// alignment 1, the default, 0x007ddd20).
	const float lineY = std::floor(rowY + (node.rowHeight - (maxBottom - minTop)) * 0.5f);
	for (const Placed& p : glyphs) {
		const Glyph& g = *p.glyph;
		const float tw = static_cast<float>(std::max(p.font->textureWidth, 1));
		const float th = static_cast<float>(std::max(p.font->textureHeight, 1));
		pen += g.before;
		const float gx = pen, gy = lineY + (static_cast<float>(g.top) - minTop);
		const float gw = static_cast<float>(g.x1 - g.x0), gh = static_cast<float>(g.y1 - g.y0);
		const auto glyph = [&](float dx, float dy, const float rgba[4]) {
			if (gw > 0 && gh > 0) {
				out.push_back({p.font->name + ".dds", gx + dx, gy + dy, gx + dx + gw, gy + dy + gh,
					static_cast<float>(g.x0) / tw, static_cast<float>(g.y0) / th, static_cast<float>(g.x1) / tw,
					static_cast<float>(g.y1) / th, {rgba[0], rgba[1], rgba[2], rgba[3]}, 0});
			}
		};
		const float shade[4] = {0.15f, 0.15f, 0.15f, textColor[3] * alpha};
		if (node.listOutline) {
			for (const auto& d : {std::pair {1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}}) {
				glyph(static_cast<float>(d.first), static_cast<float>(d.second), shade);
			}
		}
		const float tint[4] = {p.highlight ? 0.996f : textColor[0], p.highlight ? 0.639f : textColor[1],
			p.highlight ? 0.169f : textColor[2], textColor[3] * alpha};
		glyph(0, 0, tint);
		pen += g.width + g.after + (node.listOutline ? 1 : 0);
	}
}

void HudManager::setMap(const std::string& texture, float originX, float originZ, float width, float depth)
{
	m_mapTexture = texture;
	m_satelliteContacts.clear();
	m_uavContacts.clear();
	m_satelliteSweep.reset();
	m_previousSatelliteSweep.reset();
	m_mapOrigin[0] = originX;
	m_mapOrigin[1] = originZ;
	m_mapSize[0] = std::max(width, 1.0f);
	m_mapSize[1] = std::max(depth, 1.0f);
}

bool HudManager::appendSatelliteContacts(std::vector<MapMarker>& markers, int commanderTeam, double now,
	const std::vector<SatelliteTarget>& targets)
{
	if (commanderTeam != m_satelliteTeam) {
		m_satelliteContacts.clear();
		m_previousSatelliteSweep.reset();
		m_satelliteTeam = commanderTeam;
	}
	const auto previous = std::exchange(m_previousSatelliteSweep, m_satelliteSweep);
	if (commanderTeam == 0) {
		return false;
	}
	for (auto it = m_satelliteContacts.begin(); it != m_satelliteContacts.end();) {
		if (it->second <= now) {
			it = m_satelliteContacts.erase(it);
		} else {
			++it;
		}
	}
	// 0x00791480 tests the east edge of the strip, in world X. Use
	// the previous frame's edge for every contact so a long frame covers
	// the skipped section. The first sample uses retail's 10 m fallback.
	const float width = m_mapSize[0] + kSatelliteSweepWidth;
	const float edge = m_mapOrigin[0] + m_satelliteSweep.value_or(0) * width;
	const bool advanced = m_satelliteSweep && (!previous || *m_satelliteSweep > *previous);
	const float from = previous ? m_mapOrigin[0] + *previous * width : edge - 10.0f;
	bool beep = false;
	for (const SatelliteTarget& target : targets) {
		if (advanced && target.x >= from && target.x < edge) {
			// 0x00790d60/0x007840c0 hold for 7 seconds (gameLogic
			// +0x240), then 0x00784475 fades the contact over 2 seconds.
			beep |= m_satelliteContacts.try_emplace(target.object, now + 9.0).second;
		}
		const auto hit = m_satelliteContacts.find(target.object);
		if (hit != m_satelliteContacts.end()) {
			MapMarker dot {"Ingame/Player/Icons/Minimap/mini_SatelliteObject.dds", target.x, target.z, 16};
			dot.upright = true;
			dot.color[1] = dot.color[2] = 0;
			dot.color[3] = std::min(1.0, (hit->second - now) / 2.0);
			markers.push_back(std::move(dot));
		}
	}
	return beep;
}

bool HudManager::appendUavContacts(int team, double now, float x, float z, float radius, const std::vector<UavTarget>& targets)
{
	if (team != m_uavTeam) {
		m_uavContacts.clear();
		m_uavTeam = team;
	}
	for (auto it = m_uavContacts.begin(); it != m_uavContacts.end();) {
		if (it->second <= now) {
			it = m_uavContacts.erase(it);
		} else {
			++it;
		}
	}
	// 0x00791660: use the same expanding ground ring as drawMap.
	// The marker holds for 0.3 s, then fades over 0.5 s.
	const float edge = radius * m_mapPulseTime / kMapPulsePeriod;
	bool detected = false;
	for (const UavTarget& target : targets) {
		const float distance = std::hypot(target.marker.x - x, target.marker.z - z);
		if (radius > 0 && distance <= radius && std::fabs(distance - edge) < 2.5f) {
			detected |= m_uavContacts.try_emplace(target.object, now + 0.8).second;
		}
		const auto hit = m_uavContacts.find(target.object);
		if (hit != m_uavContacts.end()) {
			MapMarker marker = target.marker;
			marker.color[1] = marker.color[2] = 0;
			marker.color[3] = std::min(1.0, (hit->second - now) / 0.5);
			m_mapMarkers.push_back(std::move(marker));
		}
	}
	return detected;
}

// The left button's release: the mouse-over nodes under the pointer run
// their event 3 commands (the kit screen's drop targets, 0x00798cf0).
void HudManager::release(float x, float y)
{
	// Reverse draw order so topmost overlapping drop targets win first.
	for (auto it = m_mouseOverHits.rbegin(); it != m_mouseOverHits.rend(); ++it) {
		if (x >= it->x0 && x <= it->x1 && y >= it->y0 && y <= it->y1) {
			runCommands(it->node->mouseOverCommands, 3);
		}
	}
}

// A click: the topmost button drawn there runs its press (event 0) and
// release (event 3) commands (the alternate button its
// setButtonNodeAltConCmd ones). True when a button took it.
bool HudManager::click(float x, float y, bool alternate)
{
	// A list's row (Bf2NewListBoxNode's click, 0x007dd3b0 reads its cells):
	// the row is selected, the column under the pointer kept (the list's
	// +0xc, which the squad menu switches on), and the list's commands run:
	// event 1, then 2 when the same row was clicked within half a second.
	for (auto it = m_listHits.rbegin(); !alternate && it != m_listHits.rend(); ++it) {
		if (x < it->x0 || x > it->x1 || y < it->y0 || y > it->y1) {
			continue;
		}
		const int data = it->node->listData;
		// The column whose left edge is the nearest one left of the pointer;
		// of columns sharing that edge the last (the squad list's lock is
		// column 8 over its frame's 7, JOIN 10 over its button's 9: 0x007a81b0).
		int column = 0;
		for (size_t i = 0; i < it->columns.size(); ++i) {
			if (x >= it->columns[i] && it->columns[i] >= it->columns[static_cast<size_t>(column)]) {
				column = static_cast<int>(i);
			}
		}
		const bool twice = m_listClick.data == data && m_listClick.row == it->row && m_clock - m_listClickTime < 0.5f;
		m_listClick = {data, it->row, column};
		m_listClickTime = m_clock;
		m_listSelection[data] = it->row;
		if (m_run) {
			for (int event : twice ? std::initializer_list<int> {1, 2} : std::initializer_list<int> {1}) {
				for (const auto& [when, command] : it->node->listCommands) {
					if (when == event) {
						m_run(command);
					}
				}
			}
		}
		return true;
	}
	for (auto it = m_buttonHits.rbegin(); it != m_buttonHits.rend(); ++it) {
		if (x < it->x0 || x > it->x1 || y < it->y0 || y > it->y1) {
			continue;
		}
		const auto& commands = alternate ? it->node->altCommands : it->node->buttonCommands;
		if (commands.empty()) {
			continue;
		}
		if (m_run) {
			for (int event : {0, 3}) {
				for (const auto& [when, command] : commands) {
					if (when == event) {
						m_run(command);
					}
				}
			}
		}
		return true;
	}
	return false;
}

int HudManager::mapMarkerAt(float x, float y) const
{
	for (auto it = m_mapHits.rbegin(); it != m_mapHits.rend(); ++it) {
		if (x >= it->x0 && x <= it->x1 && y >= it->y0 && y <= it->y1) {
			return it->id;
		}
	}
	return -1;
}

bool HudManager::mapWorldAt(float x, float y, float& worldX, float& worldZ) const
{
	const MapView& m = m_mapView;
	if (!m.drawn || x < m.x0 || x > m.x1 || y < m.y0 || y > m.y1) {
		return false;
	}
	// Undo the rotation of the last drawn map about the node's centre.
	const float turn = m.turn;
	if (turn != 0) {
		const float cx = (m.x0 + m.x1) * 0.5f, cy = (m.y0 + m.y1) * 0.5f;
		const float c = std::cos(-turn), s = std::sin(-turn);
		const float dx = x - cx, dy = y - cy;
		x = cx + dx * c + dy * s;
		y = cy + dy * c - dx * s;
	}
	const float u = (x - m.mapX) / m.mapW;
	const float v = (y - m.mapY) / m.mapH;
	worldX = m_mapOrigin[0] + u * m_mapSize[0];
	worldZ = m_mapOrigin[1] + (1 - v) * m_mapSize[1];
	return true;
}

namespace {

constexpr float kTwoPi = 6.2831855f, kPi = 3.1415927f;

// An angle into [-pi, pi) (0x0078f680's 2pi (a / 2pi - floor(a / 2pi + 0.5))).
float wrapAngle(float a)
{
	const float turns = a / kTwoPi;
	return (turns - std::floor(turns + 0.5f)) * kTwoPi;
}

// 0x00778e20: the turn from b to a, at most half a turn either way (its
// size is what the callers take).
float angleBetween(float a, float b)
{
	float d = 0 <= a || b <= 0 ? a - b : b - a;
	if (std::abs(d) > kPi) {
		d = kTwoPi - std::abs(d);
	}
	return d;
}

// 0x00778d00: which way `current` turns to reach `target`: 0 within eps
// (also a turn away), else -1 or 1, across +-pi the short way.
int turnSide(float target, float current, float eps)
{
	if (std::abs(current - target) < eps || std::abs(current - (target + kTwoPi)) < eps ||
		std::abs(current - (target - kTwoPi)) < eps) {
		return 0;
	}
	if (std::abs(target - current) > kPi) {
		if (current < 0 && target > 0) {
			return -1;
		}
		if (current > 0 && target < 0) {
			return 1;
		}
	}
	return static_cast<int>(std::ceil((target - current) / std::abs(target - current)));
}

// 1 - e^(-k t), the exe's exp (0x00614830) taking its power within +-10.
float easeStep(float seconds, float k)
{
	return 1 - std::exp(std::clamp(-seconds * k, -10.0f, 10.0f));
}

} // namespace

void HudManager::setMapHeading(float radians)
{
	if (std::abs(angleBetween(radians, m_mapAngle)) <= 0.2f) {
		if (!m_mapWobbled) {
			m_mapWobbling = true;
		}
	} else {
		m_mapWobbled = false;
		m_mapWobbling = false;
		m_mapWobbleTime = 0;
		m_mapWobbleSide = radians - m_mapAngle > 0 ? 1.0f : -1.0f;
		if (std::abs(m_mapAngle - radians) > kPi) {
			if (m_mapAngle > 0 && radians < 0) {
				m_mapWobbleSide = 1;
			} else if (m_mapAngle < 0 && radians > 0) {
				m_mapWobbleSide = -1;
			}
		}
	}
	m_mapHeading = radians;
}

// 0x007791a0: +0xab0 = 0.18 sin(fmod(4 t, 2 pi)); the ring's side is its
// size times 1 - 0.18 / 2 + that (0x0078eb9c).
float HudManager::mapPulseScale() const
{
	constexpr float amplitude = 0.18f; // +0xaac
	return 1 - amplitude * 0.5f + amplitude * std::sin(4 * m_mapPulseTime);
}

void HudManager::tickMapTurn(float seconds, bool alive)
{
	// The pulse clock (+0xaa4, 4 rad/s): wrapped at its period, as the
	// exe's fmod and its reset past 100 s keep it small.
	m_mapPulseTime = std::fmod(m_mapPulseTime + seconds, kMapPulsePeriod);
	const bool settled = m_mapSizeSettled; // the update's local copy of +0x816
	// MapStatic's change (the map's event 10, 0x00779890): the angles to 0.
	const bool isStatic = number("MapStatic") != 0;
	if (isStatic != m_mapStatic) {
		m_mapTurn = m_mapAngle = m_mapDelayed = 0;
		m_mapStatic = isStatic;
	}
	// Screen entry clears the turn's settled flag (0x0077ef95) and
	// targets north (0x0078f7e4) while the map is still small.
	const bool large = number("MapFullSize") != 0 || number("CommanderShow") != 0;
	if (large != m_mapRequestedLarge) {
		m_mapRequestedLarge = large;
		m_mapTurnCaught = false;
	}
	if (m_mapAtMini) {
		if (!m_mapStatic && alive) {
			const float target = large ? 0.0f : wrapAngle(m_mapHeading);
			const float ease = easeStep(seconds, 9);
			m_mapAngle = wrapAngle(m_mapAngle);
			if (const int side = turnSide(target, m_mapAngle, 0.001f)) {
				m_mapAngle += ease * std::abs(angleBetween(target, m_mapAngle)) * static_cast<float>(side);
			} else {
				m_mapAngle = target;
			}
			// The compass's target: the angle, or with the wobble once a
			// turn settles (+0x817: sin(4.5 t) by 0.3 - 0.4 t to its side,
			// for 0.75 s).
			if (!m_mapWobbling) {
				m_mapCompassTarget = wrapAngle(m_mapAngle);
			} else {
				const float size = 0.3f - m_mapWobbleTime * 0.4f;
				m_mapWobble = std::sin(m_mapWobbleTime * 4.5f) * size * m_mapWobbleSide;
				m_mapCompassTarget = wrapAngle(m_mapAngle + m_mapWobble);
				if (size > 0) {
					m_mapWobbleTime += seconds;
				} else {
					m_mapWobbled = true;
					m_mapWobbling = false;
					m_mapWobble = 0;
					m_mapWobbleTime = 0;
				}
			}
			m_mapDelayed = wrapAngle(m_mapDelayed);
			if (const int side = turnSide(m_mapCompassTarget, m_mapDelayed, 0.001f)) {
				m_mapDelayed += ease * std::abs(angleBetween(m_mapCompassTarget, m_mapDelayed)) * static_cast<float>(side);
			} else {
				m_mapDelayed = m_mapCompassTarget;
			}
			// The map's own turn: up to 100 steps of 0.007 (0.05 once it
			// has caught up at a settled size) of the ease towards the
			// heading, taking it once within 0.2.
			const bool slow = !settled || !m_mapTurnCaught;
			for (int i = 0; i < 100; ++i) {
				const int side = turnSide(target, m_mapTurn, 0.2f);
				if (side == 0) {
					m_mapTurn = target;
					if (slow) {
						m_mapTurnCaught = true;
					}
					break;
				}
				if (slow) {
					m_mapTurnCaught = false;
				}
				m_mapTurn += ease * (slow ? 0.007f : 0.05f) * static_cast<float>(side);
			}
		} else {
			m_mapTurn = m_mapAngle = m_mapDelayed = 0;
			m_mapTurnCaught = true;
		}
	}
}

void HudManager::setMapArea(float minX, float minZ, float maxX, float maxZ)
{
	m_mapAreaSet = true;
	m_mapArea[0] = minX;
	m_mapArea[1] = minZ;
	m_mapArea[2] = maxX;
	m_mapArea[3] = maxZ;
}

// The shown area as parts of the map (0x0078b490), for a big map of
// refX x refY pixels: the combat area's bounds in its pixels, widened by
// 20 pixels a side (when that leaves the map, by half the overshoot, and
// the whole map if that's negative), kept off the negative side, made
// square about its centre and kept inside the map. The whole map unset.
void HudManager::shownArea(float refX, float refY, float area[4]) const
{
	area[0] = area[1] = 0; // offset x, y
	area[2] = area[3] = 1; // size x, y
	refX = refX > 0 ? refX : 600;
	refY = refY > 0 ? refY : 600;
	if (m_mapAreaSet) {
		float minX = (m_mapArea[0] - m_mapOrigin[0]) / m_mapSize[0] * refX;
		float minY = (1 - (m_mapArea[3] - m_mapOrigin[1]) / m_mapSize[1]) * refY;
		float sizeX = (m_mapArea[2] - m_mapArea[0]) / m_mapSize[0] * refX;
		float sizeY = (m_mapArea[3] - m_mapArea[1]) / m_mapSize[1] * refY;
		float margin = 20; // 0xc38
		if (refX < minX + sizeX + margin) {
			margin = (minX + sizeX - refX) / 2;
		}
		if (refY < minY + sizeY + margin) {
			margin = (minY + sizeY - refY) / 2;
		}
		if (margin >= 0) {
			sizeX += margin * 2;
			sizeY += margin * 2;
			minX -= margin;
			minY -= margin;
		} else {
			sizeX = refX;
			sizeY = refY;
			minX = minY = 0;
		}
		minX = std::max(minX, 0.0f);
		minY = std::max(minY, 0.0f);
		if (sizeX <= sizeY) {
			float d = sizeY - sizeX;
			sizeX = sizeY;
			if (refX < minX - d / 2 + sizeX) {
				d = (minX + sizeX - refX) * 2;
			}
			minX -= d / 2;
		} else {
			float d = sizeX - sizeY;
			sizeY = sizeX;
			if (refY < minY - d / 2 + sizeY) {
				d = (minY + sizeY - refY) * 2;
			}
			minY -= d / 2;
		}
		area[0] = minX / refX;
		area[1] = minY / refY;
		area[2] = sizeX / refX;
		area[3] = sizeY / refY;
	}
}

// Bf2MenuMapNode::render (0x00795620) with its zoom (0x0077b7b0,
// 0x0077a390; eased at 0x007901f0) and its shown area (0x0078b490).
//
// The node is the minimap's or the big map's rectangle (setMiniPos/Size,
// setMaxiPos/Size, from the screen's centre). The zoom is 2.3 to the power
// of a level, divided by the shown area's share of the map (so that at
// level 0 the shown area fills the node). The level eases to its target
// by 1 - e^(-6 dt) a frame, settling within 0.0001. The targets by the
// zoom index (1 at start, 0x00780xxx's 0x74c):
//   minimap on foot     0.5  1.5  2.5   (0x754)
//   minimap in vehicle  0    1    2     (0x760)
//   big map             0    1    2     (0x76c; the exe fits its third
//                                        to the camera's view, 0x007796c0)
// times 1, 2 and 2.3 (0x778) on the minimap when the camera is inside a
// Titan (RendDX9's ObjectDrawer flag, 0x100b9db0). The big map is drawn at
// index 0 (the exe's per-screen indices, 0x718, give 0 to the spawn and
// commander screens).
//
// The map's texture is the node's size times the zoom, placed with the
// focus at the node's centre, then pushed back so that the shown area
// covers the node; it is cut to the node and drawn white at the map's
// transparency (0x7b0: MenuMapAlpha while playing, else 1; below).
//
// Ordinary markers (0x0077c610) keep their pixel size at every zoom: a marker's
// rectangle is floor(its point - size / 2) by floor(size) (the exe takes
// a further half pixel off each for Direct3D 9's pixel centres), turned
// by its yaw and cut to the node.
std::string spawnLabelText(std::string label)
{
	if (label.rfind("CPNAME_", 0) == 0) {
		size_t cut = 0;
		for (int part = 0; part < 3 && cut != std::string::npos; ++part) {
			cut = label.find('_', cut);
			cut = cut == std::string::npos ? cut : cut + 1;
		}
		if (cut != std::string::npos && cut < label.size()) {
			label.erase(0, cut);
			for (size_t i = label.size(); i-- > 1;) {
				if (std::isupper(static_cast<unsigned char>(label[i])) && std::islower(static_cast<unsigned char>(label[i - 1]))) {
					label.insert(i, " ");
				}
			}
		}
	}
	if (label.rfind("ID_", 0) == 0) {
		label.erase(0, 3);
	}
	label.erase(0, label.rfind("CP_", 0) == 0 || label.rfind("cp_", 0) == 0 ? 3 : 0);
	std::replace(label.begin(), label.end(), '_', ' ');
	return label;
}

std::string titanSpawnLabel(const std::string& titan, const std::string& baseName)
{
	return spawnLabelText(baseName) == titan ? titan + " (inside)" : titan;
}

void HudManager::drawMap(const Node& node, float alpha, float seconds, std::vector<HudQuad>& out)
{
	m_mapHits.clear();
	const MapView previous = m_mapView;
	m_mapView.drawn = false;
	if (m_mapTexture.empty()) {
		return;
	}
	// The size update (0x0078fd8e) waits for the turn to settle at north.
	const bool commander = number("CommanderShow") != 0;
	const bool full = (number("MapFullSize") != 0 || commander) && m_mapTurn == 0;
	const bool spawning = number("SpawnShow") != 0;
	const float* pos = full ? node.maxiPos : node.miniPos;
	const float* size = full ? node.maxiSize : node.miniSize;
	// The commander screen's map at setCommanderPos/Size (-300/-300,
	// 600/600: the square between its black borders).
	const auto commanderPos = setting("HudBuilder.setCommanderPos");
	const auto commanderSize = setting("HudBuilder.setCommanderSize");
	if (full && commander && commanderSize[0] > 0 && commanderSize[1] > 0) {
		pos = commanderPos.data();
		size = commanderSize.data();
	}
	// Retail eases the map rectangle toward its authored position and size
	// at 1 - exp(-6 dt) (0x0079073f through 0x00790a6d).
	const float layoutStep = easeStep(seconds, 6);
	const auto easeAxis = [&](float current, float target) {
		if (!previous.drawn || std::abs(target - current) <= 0.1f) {
			return target;
		}
		return current + (target - current) * layoutStep;
	};
	const float nx = easeAxis(previous.x0, 400 + pos[0]);
	const float ny = easeAxis(previous.y0, 300 + pos[1]);
	const float nw = easeAxis(previous.x1 - previous.x0, size[0]);
	const float nh = easeAxis(previous.y1 - previous.y0, size[1]);
	// The small-size flag for the next turn update uses the 3 px tolerance
	// at 0x00790b8e. Commander layout has its own size classification.
	m_mapAtMini = !(full && commander) && nw < node.miniSize[0] + 3 && nh < node.miniSize[1] + 3;
	m_mapSizeSettled = std::abs(nw - size[0]) < 3 && std::abs(nh - size[1]) < 3;
	// The map texture's alpha (+0x7b0) eased towards its target (+0x7b8):
	// 0 with the overhead view on; while playing (the map's state 0,
	// 0x00780940) the HUD's MenuMapAlpha, the profile's minimap
	// transparency (GeneralSettings 0x0049bad0), else 1. Down by a tenth
	// of (1 - e^(-9 t)) a frame, up by a fifth of it (0x00790400). The
	// markers take MenuMapIconAlpha the same way (+0x7a4, eased at +0x79c).
	const bool playing = !full && number("CommanderShow") == 0;
	const float mapAlphaTarget = m_overhead ? 0.0f : playing ? std::clamp(number("MenuMapAlpha"), 0.0f, 1.0f) : 1.0f;
	const float iconAlpha = playing ? std::clamp(number("MenuMapIconAlpha"), 0.0f, 1.0f) : 1.0f;
	if (std::abs(m_mapAlpha - mapAlphaTarget) < 0.01f) {
		m_mapAlpha = mapAlphaTarget;
	} else if (mapAlphaTarget <= m_mapAlpha) {
		m_mapAlpha = std::max(m_mapAlpha - (1 - std::exp(-seconds * 9)) * 0.1f, mapAlphaTarget);
	} else {
		m_mapAlpha = std::min(m_mapAlpha + (1 - std::exp(-seconds * 9)) * 0.2f, mapAlphaTarget);
	}
	// The zoom level.
	static const float kFoot[3] = {0.5f, 1.5f, 2.5f}, kVehicle[3] = {0, 1, 2}, kTitan[3] = {1, 2, 2.3f};
	// The commander map uses its own zoom levels (0x0077a390, defaults at
	// 0x00787b96). At level 2 the live camera sets the scale below.
	const float target = commander ? static_cast<float>(m_commanderZoomIndex)
		: full ? 0.0f
		: (m_mapInVehicle ? kVehicle : kFoot)[m_mapZoomIndex] *
				(m_mapInsideTitan ? kTitan[m_mapZoomIndex] : 1.0f);
	if (!m_mapLevelSet) {
		m_mapLevel = target;
		m_mapLevelSet = true;
	} else if (std::abs(target - m_mapLevel) < 0.0001f) {
		m_mapLevel = target;
	} else {
		m_mapLevel += (1 - std::exp(-seconds * 6)) * (target - m_mapLevel);
	}
	// The shown area as parts of the map (shownArea).
	float area[4];
	shownArea(node.maxiSize[0], node.maxiSize[1], area);
	m_mapReference[0] = node.maxiSize[0];
	m_mapReference[1] = node.maxiSize[1];
	const float zoom = std::pow(2.3f, m_mapLevel);
	m_mapZoomShown[0] = zoom / area[2]; // 0x0077b7b0's zoom
	m_mapZoomShown[1] = zoom / area[3];
	// Where the whole map goes.
	float mapW = nw * zoom / area[2], mapH = nh * zoom / area[3];
	const float fu = (m_mapFocus[0] - m_mapOrigin[0]) / m_mapSize[0];
	const float fv = 1 - (m_mapFocus[1] - m_mapOrigin[1]) / m_mapSize[1];
	float mapX = nx + nw / 2 - fu * mapW;
	float mapY = ny + nh / 2 - fv * mapH;
	const float offX = area[0] * mapW, offY = area[1] * mapH;
	const float shownW = area[2] * mapW, shownH = area[3] * mapH;
	if (nx < mapX + offX) {
		mapX = nx - offX;
	}
	mapW = std::max(mapW, nw);
	if (ny < mapY + offY) {
		mapY = ny - offY;
	}
	mapH = std::max(mapH, nh);
	if (mapX + offX + shownW < nx + nw) {
		mapX = nx + nw - (offX + shownW);
	}
	if (mapY + offY + shownH < ny + nh) {
		mapY = ny + nh - (offY + shownH);
	}
	if (m_overhead && m_overheadWidth > 0) {
		// The overhead view: the node's height spans the camera's ground
		// width about the camera (0x0077c4b0's zoom, unclamped; the exe
		// doesn't ease it, +0x898), so the marks lie on what it sees.
		const float perMetre = nh / m_overheadWidth;
		mapW = m_mapSize[0] * perMetre;
		mapH = m_mapSize[1] * perMetre;
		mapX = nx + nw / 2 - (m_overheadPoint[0] - m_mapOrigin[0]) / m_mapSize[0] * mapW;
		mapY = ny + nh / 2 - (1 - (m_overheadPoint[1] - m_mapOrigin[1]) / m_mapSize[1]) * mapH;
	}
	// The map's turn (+0x80c, tickMapTurn): the texture and the layer
	// turned about the node's centre (0x0077cba0 / 0x0077d200 -> 0x00870f60,
	// a positive turn counter-clockwise on the screen; HudQuad's rotation
	// is clockwise), then cut to the node.
	const float mapTurn = m_mapTurn;
	const float turnDegrees = mapTurn * 57.29578f;
	const float centreX = nx + nw * 0.5f, centreY = ny + nh * 0.5f;
	const auto turned = [&](HudQuad& q) {
		if (turnDegrees != 0) {
			q.rotation = -turnDegrees;
			q.pivotSet = true;
			q.pivot[0] = centreX;
			q.pivot[1] = centreY;
		}
	};
	HudQuad map {m_mapTexture, mapX, mapY, mapX + mapW, mapY + mapH, 0, 0, 1, 1, {1, 1, 1, alpha * m_mapAlpha}, 0};
	turned(map);
	if (map.color[3] > 0 && clipTo(map, nx, ny, nx + nw, ny + nh)) {
		out.push_back(map);
	}
	// The combat-area layer over the same rectangle, at the map's alpha
	// times the node's (0x0077d200: +0x7b4 x +0x7b0), before the markers.
	if (!m_mapLayer.empty()) {
		HudQuad layer {m_mapLayer, mapX, mapY, mapX + mapW, mapY + mapH, 0, 0, 1, 1, {1, 1, 1, alpha * m_mapAlpha}, 0};
		turned(layer);
		if (layer.color[3] > 0 && clipTo(layer, nx, ny, nx + nw, ny + nh)) {
			out.push_back(layer);
		}
	}
	m_mapView = {true, nx, ny, nx + nw, ny + nh, mapX, mapY, mapW, mapH, mapTurn, m_frameNumber};
	std::vector<Hit> labelRects;
	std::vector<HudQuad> tooltips; // drawn last, over the later markers' icons
	// A world point on the screen: on the map, then turned with it about the node's centre.
	const auto screenPoint = [&](float x, float z, float& sx, float& sy) {
		sx = mapX + (x - m_mapOrigin[0]) / m_mapSize[0] * mapW;
		sy = mapY + (1 - (z - m_mapOrigin[1]) / m_mapSize[1]) * mapH;
		if (turnDegrees != 0) {
			const float c = std::cos(mapTurn), s = std::sin(mapTurn);
			const float dx = sx - centreX, dy = sy - centreY;
			sx = centreX + dx * c + dy * s;
			sy = centreY + dy * c - dx * s;
		}
	};
	for (const MapMarker& marker : m_mapMarkers) {
		if (marker.line) {
			// 0x0077bfd0 / 0x0077c610: the strip on the midpoint of its two points, `size` wide by their distance,
			// its top towards the second (0x0077bfd0 turns it -pi/2 - atan2 of the two, then 0x00791090 adds the map's turn).
			float ax, ay, bx, by;
			screenPoint(marker.x, marker.z, ax, ay);
			screenPoint(marker.toX, marker.toZ, bx, by);
			const float length = std::hypot(bx - ax, by - ay);
			if (length < 1) {
				continue;
			}
			const float side = std::floor(marker.size), tall = std::floor(length);
			const float x0 = std::floor((ax + bx) * 0.5f - marker.size * 0.5f), y0 = std::floor((ay + by) * 0.5f - length * 0.5f);
			HudQuad q {kTextureRoot + slashes(marker.texture), x0, y0, x0 + side, y0 + tall, 0, 0, 1, 1,
				{marker.color[0], marker.color[1], marker.color[2], marker.color[3] * alpha * (marker.iconAlpha ? iconAlpha : 1.0f)},
				std::atan2(bx - ax, ay - by) * 57.29578f};
			if (clipTo(q, nx, ny, nx + nw, ny + nh)) {
				out.push_back(q);
			}
			continue;
		}
		float u = (marker.x - m_mapOrigin[0]) / m_mapSize[0];
		float v = 1 - (marker.z - m_mapOrigin[1]) / m_mapSize[1];
		if (marker.clamp && m_mapZoomShown[1] > 0) {
			// 0x0077e100: the point about the map's centre within
			// +-(0.5 - 0.02 / zoom) of its side, both axes by the y zoom.
			const float k = std::min(0.02f / m_mapZoomShown[1], 0.5f);
			u = std::clamp(u, k, 1 - k);
			v = std::clamp(v, k, 1 - k);
		}
		float sx = mapX + u * mapW, sy = mapY + v * mapH;
		// 0x0077c610: the icon turned about its point by its angle less the
		// map's turn, then with the map about the node's centre: its point
		// moves with the map and it keeps its heading on it.
		if (turnDegrees != 0) {
			const float c = std::cos(mapTurn), s = std::sin(mapTurn);
			const float dx = sx - centreX, dy = sy - centreY;
			sx = centreX + dx * c + dy * s;
			sy = centreY + dy * c - dx * s;
		}
		// 0x0077bdd0: zoomOnMinimap forces the vehicle's size AND offset
		// through current map size / maxi size, with the relation's 0.7
		// scale (0x00785836). Fixed-size aircraft must not drift off its deck.
		const float scaleX = marker.zoomWithMap ? 0.7f * mapW / m_mapReference[0] : 1.0f;
		const float scaleY = marker.zoomWithMap ? 0.7f * mapH / m_mapReference[1] : 1.0f;
		// shortcut: the ring's phase is the map's pulse clock, not one reset when the UAV goes up (retail +0xb5c); the same 4 rad/s.
		const float radar = marker.radar ? m_mapPulseTime / kMapPulsePeriod : 1.0f;
		const float pulse = (marker.pulse ? mapPulseScale() : 1.0f) * radar;
		const float pixels = (marker.worldSize > 0 ? marker.worldSize / m_mapSize[0] * mapW : marker.size * scaleX) * pulse;
		const float height = marker.height > 0 ? marker.height * scaleY * pulse : pixels;
		const float offsetX = marker.offsetX * scaleX, offsetY = marker.offsetY * scaleY;
		const float side = std::floor(pixels);
		const float tall = std::floor(height);
		// 0x0077c610: the rectangle at floor(point + offset - size / 2), turned
		// about its centre less the offset (the point).
		const float x0 = std::floor(sx + offsetX - pixels * 0.5f);
		const float y0 = std::floor(sy + offsetY - height * 0.5f);
		if (x0 + side <= nx || x0 >= nx + nw || y0 + tall <= ny || y0 >= ny + nh) {
			continue;
		}
		HudQuad q {kTextureRoot + slashes(marker.texture), x0, y0, x0 + side, y0 + tall, 0, 0, 1, 1,
			{marker.color[0], marker.color[1], marker.color[2], marker.color[3] * alpha * (marker.iconAlpha ? iconAlpha : 1.0f) * (marker.radar ? 1 - radar : 1.0f)},
			marker.upright ? 0.0f : marker.yaw - turnDegrees};
		q.sweep = marker.sweep;
		if (marker.offsetX != 0 || marker.offsetY != 0) {
			q.pivotSet = true;
			q.pivot[0] = x0 + side * 0.5f - offsetX;
			q.pivot[1] = y0 + tall * 0.5f - offsetY;
		}
		if (!clipTo(q, nx, ny, nx + nw, ny + nh)) {
			continue;
		}
		out.push_back(q);
		// The retail deployment map draws the spawn points as bare icons, no
		// text. The name is the port's addition to tell the points apart, so
		// it shows only under the pointer (a tooltip), not beside every icon.
		const bool hovered = m_pointer[0] >= x0 && m_pointer[0] <= x0 + side && m_pointer[1] >= y0 && m_pointer[1] <= y0 + tall;
		if (!marker.label.empty() && spawning && hovered) {
			std::string label = marker.label;
			if (m_localize) {
				const std::string localized = m_localize(label);
				if (localized != label) {
					label = localized;
				}
			}
			label = spawnLabelText(std::move(label));
			const std::string fontPath = "Fonts/hudFontLocalBold_9.dif";
			if (const HudFont* f = font(fontPath)) {
				const float textWidth = f->width(label);
				float labelX = x0 + side + 3;
				if (labelX + textWidth > nx + nw - 2) {
					labelX = x0 - textWidth - 3;
				}
				if (textWidth <= nw - 4) {
					labelX = std::clamp(labelX, nx + 2, nx + nw - textWidth - 2);
				}
				const float lastLabelY = std::max(ny + 1, ny + nh - f->lineHeight - 1);
				float labelY = std::clamp(sy - f->lineHeight * 0.5f, ny + 1, lastLabelY);
				// Titan bases can have several spawn choices at one map point.
				// Stack their names so each stays readable and independently clickable.
				for (size_t attempt = 0; attempt <= labelRects.size(); ++attempt) {
					const auto collision = std::find_if(labelRects.begin(), labelRects.end(), [&](const Hit& r) {
						return labelX < r.x1 + 2 && labelX + textWidth + 2 > r.x0
							&& labelY < r.y1 + 2 && labelY + f->lineHeight + 2 > r.y0;
					});
					if (collision == labelRects.end()) break;
					labelY = collision->y1 + 2;
					if (labelY > lastLabelY) labelY = ny + 1;
				}
				labelRects.push_back({labelX, labelY, labelX + textWidth, labelY + f->lineHeight, marker.id});
				const float shadow[4] = {0, 0, 0, alpha};
				const float text[4] = {1, 1, 1, alpha};
				std::vector<HudQuad> labelQuads;
				drawString(fontPath, label, labelX + 1, labelY + 1, 0, 0, shadow, labelQuads);
				drawString(fontPath, label, labelX, labelY, 0, 0, text, labelQuads);
				for (HudQuad& glyph : labelQuads) {
					if (clipTo(glyph, nx, ny, nx + nw, ny + nh)) tooltips.push_back(std::move(glyph));
				}
			}
		}
		if (marker.id >= 0) {
			m_mapHits.push_back({std::max(x0, nx), std::max(y0, ny), std::min(x0 + side, nx + nw),
				std::min(y0 + tall, ny + nh), marker.id});
		}
	}
	out.insert(out.end(), tooltips.begin(), tooltips.end());
	if (m_satelliteSweep && number("CommanderShow") != 0) {
		// 0x00779250 / 0x0077d8e0: a 150 m strip travels east until its
		// trailing edge reaches the map's far side. It extends 30 m past
		// each north/south edge and follows the same map projection.
		const float width = kSatelliteSweepWidth * mapW / m_mapSize[0];
		const float margin = 30 * mapH / m_mapSize[1];
		const float right = mapX + *m_satelliteSweep * (mapW + width);
		HudQuad scan {"Menu/HUD/Texture/Ingame/Minimap/map_SatelliteScanLine.dds",
			right - width, mapY - margin, right, mapY + mapH + margin, 0, 0, 1, 1, {1, 1, 1, 0.8f * alpha}};
		turned(scan);
		if (clipTo(scan, nx, ny, nx + nw, ny + nh)) {
			out.push_back(std::move(scan));
		}
	}
}

// dice::meme::Bf2MiniMenuMapNode (factory 0x007e8fb0, constructor
// 0x007e8a90, vtable 0x009bb688): the commander screen's mini-map tab
// (hudBuilder.createMiniMapNode CommanderMapTabSelected CommanderMiniMap
// 6 0 133 163). A map node of its own: the level's ingameMap.tga (its event
// 8, 0x007e8910) at zoom level 0 and half the map's alpha (+0x714 0,
// +0x7b0 0.5), so the shown area fills the node; its draw (0x007e7a60)
// takes the world's size (GLSWorldSizeX / Z) and draws the layers its
// flags hold. The players are dots (0x007e8320): 2 pixels, 4 for one of
// the local player's squad, untextured, coloured by 0x007e7580 (the
// local player white, his squad (0.4, 1, 0) from 0x00b3c360, his team
// (0.254, 0.552, 0.89) and the enemy (0.87, 0.094, 0.094) from
// 0x00b3c260; the squad leader white). The local player's mark is the
// zoom square instead (micromap_zoomSquare, 120 pixels, 0x007e7f30),
// placed at the commander map's point and shrunk by its zoom: 120 /
// clamp(zoom / 2, 1, 100) a side. A click inside (0x007e7d00, button 1)
// sends the commander's camera to the point under it (slot 0x398;
// miniMapWorldAt).
void HudManager::drawMiniMap(float nx, float ny, float nw, float nh, float alpha, std::vector<HudQuad>& out)
{
	m_miniMapView.drawn = false;
	if (m_mapTexture.empty() || nw <= 0 || nh <= 0) {
		return;
	}
	float area[4];
	shownArea(m_mapReference[0], m_mapReference[1], area);
	const float mapW = nw / area[2], mapH = nh / area[3];
	const float mapX = nx - area[0] * mapW, mapY = ny - area[1] * mapH;
	HudQuad map {m_mapTexture, mapX, mapY, mapX + mapW, mapY + mapH, 0, 0, 1, 1, {1, 1, 1, alpha * 0.5f}, 0};
	if (clipTo(map, nx, ny, nx + nw, ny + nh)) {
		out.push_back(map);
	}
	m_miniMapView = {true, nx, ny, nx + nw, ny + nh, mapX, mapY, mapW, mapH};
	const auto screen = [&](float worldX, float worldZ, float& sx, float& sy) {
		sx = mapX + (worldX - m_mapOrigin[0]) / m_mapSize[0] * mapW;
		sy = mapY + (1 - (worldZ - m_mapOrigin[1]) / m_mapSize[1]) * mapH;
	};
	for (const MiniMapDot& dot : m_miniMapDots) {
		float sx = 0, sy = 0;
		screen(dot.x, dot.z, sx, sy);
		const float side = dot.squad ? 4.0f : 2.0f;
		const float x0 = std::floor(sx - side * 0.5f), y0 = std::floor(sy - side * 0.5f);
		HudQuad q {"Menu/Console/white.dds", x0, y0, x0 + side, y0 + side, 0, 0, 1, 1,
			{dot.color[0], dot.color[1], dot.color[2], dot.color[3] * alpha}, 0};
		if (clipTo(q, nx, ny, nx + nw, ny + nh)) {
			out.push_back(q);
		}
	}
	if (m_miniMapSquare) {
		const float zoomX = std::clamp(m_mapZoomShown[0] * 0.5f, 1.0f, 100.0f);
		const float zoomY = std::clamp(m_mapZoomShown[1] * 0.5f, 1.0f, 100.0f);
		const float w = std::floor(120 / zoomX), h = std::floor(120 / zoomY);
		float sx = 0, sy = 0;
		screen(m_mapFocus[0], m_mapFocus[1], sx, sy);
		HudQuad q {kTextureRoot + std::string("Ingame/Commander/micromap_zoomSquare.tga"), std::floor(sx - w * 0.5f),
			std::floor(sy - h * 0.5f), std::floor(sx - w * 0.5f) + w, std::floor(sy - h * 0.5f) + h, 0, 0, 1, 1,
			{1, 1, 1, alpha}, 0};
		if (clipTo(q, nx, ny, nx + nw, ny + nh)) {
			out.push_back(q);
		}
	}
}

bool HudManager::miniMapWorldAt(float x, float y, float& worldX, float& worldZ) const
{
	const MapView& m = m_miniMapView;
	if (!m.drawn || x < m.x0 || x > m.x1 || y < m.y0 || y > m.y1) {
		return false;
	}
	worldX = m_mapOrigin[0] + (x - m.mapX) / m.mapW * m_mapSize[0];
	worldZ = m_mapOrigin[1] + (1 - (y - m.mapY) / m.mapH) * m_mapSize[1];
	return true;
}

std::vector<std::vector<std::array<float, 4>>> sweepPieces(
	const std::vector<std::array<float, 4>>& polygon, float cx, float cy, float sweep)
{
	constexpr float kTurn = 6.2831853f;
	if (sweep >= kTurn) {
		return {polygon};
	}
	// Keeps the side where cross(d, p - centre) x sign >= 0, d the
	// direction at angle a (clockwise from up: sin a, -cos a).
	const auto cut = [cx, cy](const std::vector<std::array<float, 4>>& in, float a, float sign) {
		const float dx = std::sin(a), dy = -std::cos(a);
		const auto side = [&](const std::array<float, 4>& p) { return sign * (dx * (p[1] - cy) - dy * (p[0] - cx)); };
		std::vector<std::array<float, 4>> kept;
		for (size_t i = 0; i < in.size(); ++i) {
			const auto& a0 = in[i];
			const auto& b0 = in[(i + 1) % in.size()];
			const float sa = side(a0), sb = side(b0);
			if (sa >= 0) {
				kept.push_back(a0);
			}
			if ((sa >= 0) != (sb >= 0)) {
				const float t = sa / (sa - sb);
				std::array<float, 4> p;
				for (int k = 0; k < 4; ++k) {
					p[k] = a0[k] + (b0[k] - a0[k]) * t;
				}
				kept.push_back(p);
			}
		}
		return kept;
	};
	std::vector<std::vector<std::array<float, 4>>> pieces;
	for (float from = 0; from < sweep; from += kTurn / 4) {
		const float to = std::min(sweep, from + kTurn / 4);
		auto piece = cut(cut(polygon, from, 1), to, -1);
		if (piece.size() >= 3) {
			pieces.push_back(std::move(piece));
		}
	}
	return pieces;
}

// The hudBuilder.* / hudManager.* console methods: BF2142.exe's method
// objects of 0x0075f91a-0x00773b23 (each a constructor naming the method
// and its argument types, e.g. createTextNode 0x0076cd5a, and an executor
// at its vtable's slot 23 that calls the HUD manager or its builder:
// createTextNode 0x0076ce5e → 0x007b35d0, setTextNodeStyle 0x0076d28f →
// 0x007af920). (0x0075cba0 next to them is the HUD manager's destructor:
// its event handlers dropped, its menus deleted; the rewrite's members go
// by themselves.)
//
// Each row below as constructor / executor / argument parser (vtable slots
// 23 and 25; the parser is left out where the vtable shares one). The
// constructor's argument types are the bound lambda's, and the executor
// checks that count and passes the values on (the HudBuilder rows through
// the HUD manager's slot 0x270, its builder). setBarNodeBorder and
// setCompassNodeBorder share their executor (0x0076aebf → 0x007b0780, the
// node's slot 0x100: 0x007e9270 on a bar and a compass alike, one border);
// setBarNodeSnap's (0x00769896 → 0x007b0540) is slot 0x104, 0x007e92a0.
//   HudManager:
//     setSpottedMousePos 0x0075f9da / 0x0075faee / 0x0075fa67; setSpottedAngle 0x0075fb27 / 0x0075fbe5 / 0x0075fb98;
//     setMaximumNrOfCPs 0x0075ffbc / 0x0076007a / 0x0076002d; setPaint 0x0076009e / 0x0076015c / 0x0076010f;
//     setUpdate 0x00760187 / 0x00760245 / 0x007601f8; addTextureAtlas 0x0076035e / 0x007603cf / 0x00760411;
//     setDisplayControlpoints 0x00760486 / 0x00760544 / 0x007604f7; setDisplayTickets 0x0076056f / 0x00760642 /
//     0x007605f5; setMapStatic 0x007606b8 / 0x00760776 / 0x00760729; setTargetTop 0x007607ab / 0x00760869 /
//     0x0076081c
//   HudBuilder:
//     createMapNode 0x00760ab0 / 0x00760b3d / 0x00760bc1; createMiniMapNode 0x00760c96 / 0x00760d9a / 0x00760e3c;
//     setMiniSize 0x00760ff1 / 0x007610cf / 0x00761064; setMiniPos 0x0076114b / 0x00761229 / 0x007611be; setMaxiSize
//     0x007612a0 / 0x0076137e / 0x00761313; setMaxiPos 0x007613d2 / 0x007614b0 / 0x00761445; setCommanderSize
//     0x00761504 / 0x007615e2 / 0x00761577; setCommanderPos 0x00761636 / 0x00761714 / 0x007616a9; setZoomIcons
//     0x00761768 / 0x00761826 / 0x007617d9; setCPFont 0x00761863 / 0x007618d4 / 0x00761964; setCPFontColor
//     0x007619d9 / 0x00761b94 / 0x00761a9d; setAlphaMask 0x00761cf7 / 0x00761d81 / 0x00761e13; createListNode
//     0x00761e88 / 0x00761fcc / 0x00762086; setListNodeData 0x007622ab / 0x0076236b / 0x0076231e; setListNodeConCmd
//     0x007623a3 / 0x00762435 / 0x0076249d; setListNodeBackgroundColor 0x0076254a / 0x00762706 / 0x0076260f;
//     setListNodeSelectColor 0x0076275e / 0x0076291a / 0x00762823; setListNodeBorderColor 0x00762972 / 0x00762b2e /
//     0x00762a37; setListNodeBorder 0x00762b86 / 0x00762d42 / 0x00762c4b; setListNodeScrollbar 0x00762d90 /
//     0x00762ea4 / 0x00762e1d; setListNodeRowSpacing 0x00762ee2 / 0x00762fa2 / 0x00762f55; setListNodeScrollbarColor
//     0x00762fda / 0x00763196 / 0x0076309f; setListNodeScrollbarBackgroundColor 0x007631ee / 0x007633aa /
//     0x007632b3; setListNodeFont 0x00763402 / 0x00763494 / 0x0076351a; setListNodeOutline 0x007635c7 / 0x00763685 /
//     0x00763638; createTransformNode 0x00763cbd / 0x00763dbd / 0x00763e62; createSplitNode 0x00764017 / 0x007640a4
//     / 0x00764128; createTransformListNode 0x007641fd / 0x0076431d / 0x007643c7; addTransformListNode 0x007645b4 /
//     0x00764627 / 0x00764687; setTranformListNodePosVariable 0x007646fc / 0x0076478e / 0x007647f6;
//     setTranformListNodeOffset 0x007648a3 / 0x007649b7 / 0x00764930; createTileNode 0x007649f5 / 0x00764af9 /
//     0x00764b9b; createEditNode 0x00764efe / 0x00765002 / 0x007650a4; setEditNodeData 0x00765259 / 0x00765319 /
//     0x007652cc; setEditNodeString 0x00765351 / 0x00765411 / 0x007653c4; setEditNodeMaxLength 0x00765449 /
//     0x00765509 / 0x007654bc; setEditNodeColor 0x00765541 / 0x007656fd / 0x00765606; createOccupiedNode 0x007658fb
//     / 0x00765a1b / 0x00765ac5; setOccupiedNodeData 0x00765cb2 / 0x00765d72 / 0x00765d25;
//     setOccupiedNodePosVariable 0x00765daa / 0x00765e3c / 0x00765ea4; createObjectMarkerNode 0x00765f51 /
//     0x00766055 / 0x007660f7; setObjectMarkerNodeTexture 0x007662ac / 0x0076633e / 0x007663a6;
//     setObjectMarkerNodeTextureSize 0x00766453 / 0x007665bb / 0x007664fc; setObjectMarkerNodeObjects 0x00766601 /
//     0x007666c1 / 0x00766674; setObjectMarkerNodeLockText 0x007666f9 / 0x00766789 / 0x007667f4;
//     setObjectMarkerNodeLockTextOffset 0x007668a1 / 0x007669b5 / 0x0076692e; addObjectMarkerNodeLockTextNode
//     0x007669f3 / 0x00766a66 / 0x00766ac6; setObjectMarkerNodeLockOnType 0x00766b3b / 0x00766bfb / 0x00766bae;
//     setObjectMarkerNodeWeapon 0x00766c33 / 0x00766cf3 / 0x00766ca6; setObjectMarkerNodeRC 0x00766d2b / 0x00766deb
//     / 0x00766d9e; createHoverNode 0x00766e23 / 0x00766f27 / 0x00766fc9; createObjectSelectionNode 0x00767524 /
//     0x00767628 / 0x007676ca; setObjectSelectionNodePointerSize 0x0076787f / 0x00767993 / 0x0076790c;
//     createAnimationNode 0x007679d1 / 0x00767ad5 / 0x00767b77; createPictureNode 0x0076801d / 0x00768121 /
//     0x007681c3; setPictureNodeTexture 0x00768378 / 0x007683eb / 0x0076844b; setPictureNodeVariableTexture
//     0x00768608 / 0x0076867b / 0x007686db; setPictureNodeRotateVariable 0x00768750 / 0x007687c3 / 0x00768823;
//     setPictureNodeRotation 0x00768898 / 0x00768958 / 0x0076890b; setPictureNodeCenterPoint 0x00768990 / 0x00768aa4
//     / 0x00768a1d; setPictureNodeBorder 0x00768ae2 / 0x00768cb3 / 0x00768bbc; setPictureNodeBorderColor 0x00768d01
//     / 0x00768ebd / 0x00768dc6; createBarNode 0x00768f15 / 0x00769035 / 0x007690df; setBarNodeTexture 0x007692cc /
//     0x0076935e / 0x007693c6; setBarNodeBorder 0x0076961a / 0x0076aebf / 0x007696df; setBarNodeSnap 0x007697d6 /
//     0x00769896 / 0x00769849; setBarNodeSnapDir 0x007698ce / 0x0076998c / 0x0076993f; setBarNodeInverse 0x007699cf
//     / 0x00769a8d / 0x00769a40; setBarNodeValueVariable 0x00769ad0 / 0x00769b43 / 0x00769ba3;
//     setBarNodeIncreaseShow 0x00769e87 / 0x00769f47 / 0x00769efa; setBarNodeSpanValues 0x0076a225 / 0x0076a339 /
//     0x0076a2b2; setBarNodeRound 0x0076a37e / 0x0076a4eb / 0x0076a42c; createCompassNode 0x0076a536 / 0x0076a693 /
//     0x0076a758; setCompassNodeTexture 0x0076a9b5 / 0x0076aa47 / 0x0076aaaf; setCompassNodeBorder 0x0076ad03 /
//     0x0076aebf / 0x0076adc8; setCompassNodeSnapOffset 0x0076af0d / 0x0076b0c9 / 0x0076afd2;
//     setCompassNodeSnapTexture 0x0076b117 / 0x0076b1a7 / 0x0076b212; setCompassNodeValueVariable 0x0076b2bf /
//     0x0076b332 / 0x0076b392; setCompassNodeOffset 0x0076b407 / 0x0076b4c7 / 0x0076b47a; setCompassNodeTiltValues
//     0x0076b651 / 0x0076b765 / 0x0076b6de; createButtonNode 0x0076b7a3 / 0x0076b8a7 / 0x0076b949;
//     setButtonNodeTexture 0x0076bafe / 0x0076bb90 / 0x0076bbf8; setButtonNodeMouseArea 0x0076bca5 / 0x0076be61 /
//     0x0076bd6a; setButtonNodeConCmd 0x0076c0c3 / 0x0076c155 / 0x0076c1bb; setButtonNodeAltConCmd 0x0076c268 /
//     0x0076c2fa / 0x0076c360; setButtonNodeDebug 0x0076c5b2 / 0x0076c670 / 0x0076c623; createMouseOverNode
//     0x0076c6b3 / 0x0076c7b7 / 0x0076c859; setMouseOverNodeConCmd 0x0076cbb5 / 0x0076cc47 / 0x0076ccad;
//     createTextNode 0x0076cd5a / 0x0076ce5e / 0x0076cf00; setTextNodeString 0x0076d0b5 / 0x0076d128 / 0x0076d188;
//     setTextNodeStyle 0x0076d1fd / 0x0076d28f / 0x0076d2f5; setTextNodeOutLine 0x0076d3a2 / 0x0076d415 /
//     0x0076d475; setTextNodeOutLineOffset 0x0076d4ea / 0x0076d5fe / 0x0076d577; setTextNodeStringVariable
//     0x0076d643 / 0x0076d6b6 / 0x0076d716; setTruncate 0x0076d78b / 0x0076d849 / 0x0076d7fc; setNodeShowVariable
//     0x0076d88c / 0x0076d8ff / 0x0076d95f; setNodeShowConCmd 0x0076d9d4 / 0x0076da66 / 0x0076dacc;
//     addNodeAlphaShowEffect 0x0076db79 / 0x0076dbcc; addNodeMoveShowEffect 0x0076dbfe / 0x0076dd17 / 0x0076dc90;
//     addNodeBlendEffect 0x0076dd58 / 0x0076de6c / 0x0076dde5; setNodeAlphaVariable 0x0076e2d7 / 0x0076e34a /
//     0x0076e3aa; setNodeRGBVariables 0x0076e41f / 0x0076e4c8 / 0x0076e574; setNodeColor 0x0076e6a9 / 0x0076e865 /
//     0x0076e76e; setNodeOffset 0x0076ea0f / 0x0076eb23 / 0x0076ea9c; setNodePosVariable 0x0076eb61 / 0x0076ebf3 /
//     0x0076ec5b; setNodeTimesBlink 0x0076ed08 / 0x0076ee1c / 0x0076ed95; setNodeIntervalBlink 0x0076ee5a /
//     0x0076ef1a / 0x0076eecd; setNodeInTime 0x0076ef55 / 0x0076f015 / 0x0076efc8; setNodeOutTime 0x0076f050 /
//     0x0076f110 / 0x0076f0c3; setNodeSize 0x0076f14b / 0x0076f25f / 0x0076f1d8; setActiveObject 0x0076f508 /
//     0x0076f595 / 0x0076f619; newLayer 0x0076f6ee / 0x0076f741
//   Minimap:
//     setPaintKit 0x0076f773 / 0x0076f846 / 0x0076f7f9; setPaintAllKits 0x0076f871 / 0x0076f8c3; setPaintVehicle
//     0x0076f8e8 / 0x0076f9a6 / 0x0076f959; setPaintAllVehicles 0x0076f9d1 / 0x0076fa23; setCurrOrderList 0x0076fa48
//     / 0x0076fb06 / 0x0076fab9; setZoom 0x0076fb31 / 0x0076fb83; setFullScreenZoom 0x0076fba8 / 0x0076fc66 /
//     0x0076fc19; toggleShowKits 0x0076fc93 / 0x0076fce5; setCommanderOffset 0x0076fd10 / 0x0076fdec / 0x0076fd81;
//     setSourceBlend 0x0076fe45 / 0x0076ff03 / 0x0076feb6; setDestinationBlend 0x0076ff2e / 0x0076ffec / 0x0076ff9f;
//     setFilterColor 0x00770017 / 0x007701d2 / 0x007700db
void registerHudConsoleMethods(Console& console, HudManager& hud)
{
	const uint32_t access = ConsoleAccess::Anyone;
	HudManager* m = &hud;
	using Node = HudManager::Node;
	const auto active = [m]() { return m->active(); };
	const auto create = [&console, m](const char* method, int type) {
		bindMethod(console, std::string("HudBuilder.") + method, access,
			[m, type](std::string parent, std::string name, int x, int y, int w, int h) {
				return m->create(type, parent, name, x, y, w, h) != nullptr;
			});
	};
	// The profile's crosshair colour (GeneralOptions.con; 0..255 each, as
	// 0x0049bb20 divides them for the HUD; alpha stays opaque).
	bindMethod(console, "game.setCrossHairColor", access, [m](float r, float g, float b) {
		m->set("CrossHairColorRed", std::clamp(r / 255.0f, 0.0f, 1.0f));
		m->set("CrossHairColorGreen", std::clamp(g / 255.0f, 0.0f, 1.0f));
		m->set("CrossHairColorBlue", std::clamp(b / 255.0f, 0.0f, 1.0f));
		m->set("CrossHairColorAlpha", 1);
	});
	bindMethod(console, "HudBuilder.createSplitNode", access,
		[m](std::string parent, std::string name) { return m->create(kSplit, parent, name, 0, 0, 0, 0) != nullptr; });
	create("createTransformNode", kTransform);
	create("createPictureNode", kPicture);
	create("createTextNode", kText);
	create("createButtonNode", kButton);
	create("createObjectMarkerNode", kObjectMarker);
	create("createMouseOverNode", kMouseOver);
	create("createAnimationNode", kOther);
	create("createHoverNode", kOther);
	create("createObjectSelectionNode", kOther);
	create("createTileNode", kOther);
	create("createEditNode", kEdit);
	// setEditNodeFont 0x00765755 / 0x007657e3 / 0x0076584e: a string and a
	// bool (the parser's operator>>(bool&)).
	bindMethod(console, "HudBuilder.setEditNodeFont", access, [active](std::string font, bool) {
		if (Node* n = active()) {
			n->font = font;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setEditNodeData", access, [active](int data) {
		if (Node* n = active()) {
			n->editData = data;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setEditNodeString", access, [](int) { return true; }); // the string slot: the data's
	bindMethod(console, "HudBuilder.setEditNodeMaxLength", access, [m, active](int length) {
		if (Node* n = active()) {
			n->editMaxLength = length;
			m->setEditMaxLength(n->editData, length);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setEditNodeColor", access, [active](float r, float g, float b, float a) {
		if (Node* n = active()) {
			n->color[0] = r;
			n->color[1] = g;
			n->color[2] = b;
			n->color[3] = a;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.createBarNode", access,
		[m](std::string parent, std::string name, int type, int x, int y, int w, int h) {
			Node* node = m->create(kBar, parent, name, x, y, w, h);
			node->barType = type;
			return true;
		});
	// createTransformListNode <parent> <name> x y w h <spacing> (0x007b2b50).
	bindMethod(console, "HudBuilder.createTransformListNode", access,
		[m](std::string parent, std::string name, int x, int y, int w, int h, int spacing) {
			Node* n = m->create(kTransformList, parent, name, x, y, w, h);
			n->listSpacing = spacing;
			return true;
		});
	bindMethod(console, "HudBuilder.createOccupiedNode", access,
		[m](std::string parent, std::string name, int seat, int x, int y, int w, int h) {
			Node* n = m->create(kOccupied, parent, name, x, y, w, h);
			n->occupiedSeat = seat;
			n->occupiedWidth = w;
			n->occupiedHeight = h;
			return true;
		});
	bindMethod(console, "HudBuilder.createCompassNode", access,
		[m](std::string parent, std::string name, int direction, int x, int y, int w, int h, bool wrap, bool snap) {
			Node* n = m->create(kCompass, parent, name, x, y, w, h);
			if (n) {
				n->compassDirection = direction;
				n->compassWrap = wrap;
				n->compassSnap = snap;
			}
			return n != nullptr;
		});
	bindMethod(console, "HudBuilder.createListNode", access,
		[m](std::string parent, std::string name, int x, int y, int w, int h, int rowHeight, bool selectable) {
			Node* n = m->create(kList, parent, name, x, y, w, h);
			if (n) {
				n->rowHeight = static_cast<float>(std::max(rowHeight, 1));
				n->listSelectable = selectable;
			}
			return n != nullptr;
		});
	bindMethod(console, "HudBuilder.createMapNode", access, [m](std::string parent, std::string name) {
		return m->create(kMap, parent, name, 0, 0, 800, 600) != nullptr;
	});
	const auto mapSetting = [&console, active](const char* method, int which) {
		bindMethod(console, std::string("HudBuilder.") + method, access, [active, which](std::string value) {
			Node* n = active();
			float a = 0, b = 0;
			if (!n || n->type != kMap || std::sscanf(value.c_str(), "%f/%f", &a, &b) != 2) {
				return false;
			}
			float* target[] = {n->miniPos, n->miniSize, n->maxiPos, n->maxiSize};
			target[which][0] = a;
			target[which][1] = b;
			return true;
		});
	};
	mapSetting("setMiniPos", 0);
	mapSetting("setMiniSize", 1);
	mapSetting("setMaxiPos", 2);
	mapSetting("setMaxiSize", 3);
	// 0x007ea4a0: texture 1 is the strip (the other index is kept by the
	// bar node beneath and not drawn by the compass).
	bindMethod(console, "HudBuilder.setCompassNodeTexture", access, [active](int index, std::string texture) {
		if (Node* n = active(); n && index == 1) {
			n->compassTexture = texture;
		}
		return true;
	});
	// setCompassNodeBorder and setBarNodeBorder share their executor
	// (0x0076aebf -> 0x007b0780: the active node's slot 0x100, 0 without
	// one), which on a bar or a compass is 0x007e9270, the border at
	// +0x74..+0x80 (returning 1). Slot 0x100 of the other node types is
	// something else; not followed: they take nothing here.
	const auto setBorder = [active](int a, int b, int c, int d) {
		Node* n = active();
		if (!n || (n->type != kBar && n->type != kCompass)) {
			return false;
		}
		n->border[0] = a;
		n->border[1] = b;
		n->border[2] = c;
		n->border[3] = d;
		return true;
	};
	bindMethod(console, "HudBuilder.setCompassNodeBorder", access, setBorder);
	bindMethod(console, "HudBuilder.setCompassNodeSnapOffset", access, [active](int a, int b, int c, int d) {
		if (Node* n = active()) {
			n->compassSnapOffset[0] = a;
			n->compassSnapOffset[1] = b;
			n->compassSnapOffset[2] = c;
			n->compassSnapOffset[3] = d;
		}
		return true;
	});
	// 0x007e94c0: true is the texture past the high end, false past the low.
	bindMethod(console, "HudBuilder.setCompassNodeSnapTexture", access, [active](bool high, std::string texture) {
		if (Node* n = active()) {
			n->compassSnapTextures[high ? 0 : 1] = texture;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setCompassNodeTiltValues", access, [active](int mode, int amount) {
		if (Node* n = active()) {
			n->compassTiltMode = mode;
			n->compassTilt = static_cast<float>(amount);
		}
		return true;
	});
	// setCompassNodeTextureSize 0x0076b4ff / 0x0076b613 / 0x0076b58c: two
	// ints, which 0x007b0880 hands the compass node's slot 300 as floats.
	bindMethod(console, "HudBuilder.setCompassNodeTextureSize", access, [active](int w, int h) {
		if (Node* n = active()) {
			n->compassTextureSize[0] = static_cast<float>(w);
			n->compassTextureSize[1] = static_cast<float>(h);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setCompassNodeValueVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->compassVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setCompassNodeOffset", access, [active](int offset) {
		if (Node* n = active()) {
			n->compassOffset = offset;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeBorder", access, [active](int a, int b, int c, int d) {
		if (Node* n = active()) {
			n->listBordered = true; // 0x007add90
			n->listBorder[0] = a;
			n->listBorder[1] = b;
			n->listBorder[2] = c;
			n->listBorder[3] = d;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeData", access, [active](int data) {
		if (Node* n = active()) {
			n->listData = data;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeConCmd", access, [active](int event, std::string command) {
		if (Node* n = active()) {
			n->listCommands.emplace_back(event, command);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeFont", access, [active](std::string font, int index) {
		if (Node* n = active(); n && index >= 0 && index < 4) {
			n->listFonts[index] = font;
		}
		return true;
	});
	const auto colorSetter = [&console, active](const char* method, int which) {
		bindMethod(console, std::string("HudBuilder.") + method, access, [active, which](float r, float g, float b, float a) {
			if (Node* n = active()) {
				float* target[] = {n->listBackground, n->listSelectColor, n->listBorderColor, n->listScrollbarColor,
					n->listScrollbarBackground};
				target[which][0] = r;
				target[which][1] = g;
				target[which][2] = b;
				target[which][3] = a;
			}
			return true;
		});
	};
	colorSetter("setListNodeBackgroundColor", 0);
	colorSetter("setListNodeSelectColor", 1);
	colorSetter("setListNodeBorderColor", 2);
	colorSetter("setListNodeScrollbarColor", 3);
	colorSetter("setListNodeScrollbarBackgroundColor", 4);
	bindMethod(console, "HudBuilder.setListNodeScrollbar", access, [active](int width, int margin) {
		if (Node* n = active()) {
			n->scrollbarWidth = static_cast<float>(width);
			n->scrollbarMargin = static_cast<float>(margin);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeRowSpacing", access, [active](int spacing) {
		if (Node* n = active()) {
			n->rowSpacing = static_cast<float>(spacing);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setListNodeOutline", access, [active](bool outline) {
		if (Node* n = active()) {
			n->listOutline = outline;
		}
		return true;
	});
	// setActiveObject <parent> <node>: later calls change that node. The
	// exe's text nodes sit below a transform node of their name, the text
	// itself named "<name>TextNode" (the object markers' labels set their
	// variables on those); here one node is both.
	bindMethod(console, "HudBuilder.setActiveObject", access, [m](std::string, std::string name) {
		Node* n = m->find(name);
		const std::string suffix = "textnode";
		const std::string low = lower(name);
		if (!n && low.size() > suffix.size() && low.compare(low.size() - suffix.size(), suffix.size(), suffix) == 0) {
			n = m->find(name.substr(0, name.size() - suffix.size()));
		}
		m->setActive(n);
		return m->active() != nullptr;
	});

	bindMethod(console, "HudBuilder.setNodeColor", access, [active](float r, float g, float b, float a) {
		if (Node* n = active()) {
			n->color[0] = r;
			n->color[1] = g;
			n->color[2] = b;
			n->color[3] = a;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeShowVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->showVariable = variable;
		}
		return true;
	});
	// setNodeLogicShowVariable 0x0076e090 / 0x0076e140 / 0x0076e1ca: two
	// strings and an int (the executor hands them to 0x007b0fd0).
	bindMethod(console, "HudBuilder.setNodeLogicShowVariable", access,
		[active](std::string op, std::string variable, int value) {
			if (Node* n = active()) {
				std::string o = op;
				for (char& c : o) {
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
				n->logic.push_back({o, variable, static_cast<float>(value)});
			}
			return true;
		});
	bindMethod(console, "HudBuilder.setNodeAlphaVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->alphaVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeRGBVariables", access, [active](std::string r, std::string g, std::string b) {
		if (Node* n = active()) {
			n->rgbVariables[0] = r;
			n->rgbVariables[1] = g;
			n->rgbVariables[2] = b;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodePosVariable", access, [active](int axis, std::string variable) {
		if (Node* n = active(); n && (axis == 0 || axis == 1)) {
			n->posVariables[axis] = variable; // 0: x, 1: y
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeOffset", access, [active](int x, int y) {
		if (Node* n = active()) {
			n->x += x;
			n->y += y;
			n->offset[0] += x;
			n->offset[1] += y;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeInTime", access, [active](float t) {
		if (Node* n = active()) {
			n->inTime = t;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeOutTime", access, [active](float t) {
		if (Node* n = active()) {
			n->outTime = t;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.addNodeAlphaShowEffect", access, [active]() {
		if (Node* n = active()) {
			n->alphaShowEffect = true;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeTexture", access, [active](std::string texture) {
		if (Node* n = active()) {
			n->texture = texture;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeVariableTexture", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->textureVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeRotateVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->rotateVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeRotation", access, [active](int degrees) {
		if (Node* n = active()) {
			n->rotation = static_cast<float>(degrees);
		}
		return true;
	});
	m->setCommandRunner([&console](const std::string& line) {
		std::string output;
		console.execute(line, output);
	});
	bindMethod(console, "HudBuilder.setButtonNodeConCmd", access, [active](std::string command, int event) {
		if (Node* n = active()) {
			n->buttonCommands.emplace_back(event, command);
		}
		return true;
	});
	// What buttons run: closing a screen, setting HUD items, the scoreboard's tabs.
	bindMethod(console, "hudManager.setDone", access, [m](int done) { m->set("HudDone", static_cast<float>(done)); });
	bindMethod(console, "hudItems.setBool", access, [m](std::string name, int value) {
		m->set(name, value != 0 ? 1.0f : 0.0f);
	});
	bindMethod(console, "hudItems.setFloat", access, [m](std::string name, float value) { m->set(name, value); });
	bindMethod(console, "hudItems.setString", access, [m](std::string name, std::string value) { m->setString(name, value); });
	bindMethod(console, "scoreboard.setToggleShow", access, [m](int tab) {
		const char* tabs[] = {"ToggleScore", "ToggleSquads", "ToggleManage", "ToggleServer"};
		for (int i = 0; i < 4; ++i) {
			m->set(tabs[i], i == tab ? 1.0f : 0.0f);
		}
	});
	bindMethod(console, "HudBuilder.setButtonNodeTexture", access, [active](int index, std::string texture) {
		if (Node* n = active(); n && index >= 0 && index < 4) {
			n->buttonTextures[index] = texture;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setTextNodeString", access, [active](std::string text) {
		if (Node* n = active()) {
			n->text = text;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setTextNodeStringVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->textVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setTextNodeStyle", access, [active](std::string font, int alignment) {
		if (Node* n = active()) {
			n->font = font;
			n->alignment = alignment;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeTexture", access, [active](int index, std::string texture) {
		if (Node* n = active(); n && (index == 0 || index == 1)) {
			n->barTextures[index] = texture;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeValueVariable", access, [active](std::string variable) {
		if (Node* n = active()) {
			n->valueVariable = variable;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeSnap", access, [active](int snap) {
		if (Node* n = active()) {
			n->snap = snap;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeInverse", access, [active](bool inverse) {
		if (Node* n = active()) {
			n->inverse = inverse;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeSpanValues", access, [active](float low, float high) {
		if (Node* n = active()) {
			n->spanMin = low;
			n->spanMax = high;
		}
		return true;
	});

	// --- Transform lists (Bf2TransformListNode) ---
	// addTransformListNode <node> (0x007aed80 -> slot 0xd4, 0x007ebde0).
	bindMethod(console, "HudBuilder.addTransformListNode", access, [m, active](std::string name) {
		Node* list = active();
		Node* item = m->find(name);
		if (!list || list->type != kTransformList || !item) {
			return false;
		}
		list->listItems.push_back(item);
		return true;
	});
	// setTranformListNodePosVariable <axis> <variable> (0x007aedf0 -> slot
	// 0xd0, 0x007eb9d0: 0 x, 1 y).
	bindMethod(console, "HudBuilder.setTranformListNodePosVariable", access, [active](int axis, std::string variable) {
		Node* n = active();
		if (!n || n->type != kTransformList || axis < 0 || axis > 1 || variable.empty()) {
			return false;
		}
		n->listPosVariables[axis] = variable;
		return true;
	});
	// setTranformListNodeOffset x y (0x007ae270 -> slot 0xcc, 0x007ebd60).
	bindMethod(console, "HudBuilder.setTranformListNodeOffset", access, [active](int x, int y) {
		Node* n = active();
		if (!n || n->type != kTransformList) {
			return false;
		}
		n->listOffset[0] = x;
		n->listOffset[1] = y;
		return true;
	});

	// --- Show effects ---
	bindMethod(console, "HudBuilder.addNodeMoveShowEffect", access, [active](float angle, int distance) {
		if (Node* n = active()) {
			n->moveEffect = true;
			n->moveAngle = angle;
			n->moveDistance = static_cast<float>(distance);
		}
		return true;
	});
	bindMethod(console, "HudBuilder.addNodeBlendEffect", access, [active](int source, int destination) {
		if (Node* n = active()) {
			n->blend[0] = source;
			n->blend[1] = destination;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeTimesBlink", access, [active](int times, int) {
		if (Node* n = active()) {
			n->blinkTimes = times;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeIntervalBlink", access, [active](float seconds) {
		if (Node* n = active()) {
			n->blinkInterval = seconds;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setNodeShowConCmd", access, [m, active](std::string command, int event) {
		Node* n = active();
		if (!n || event < 0 || event > 1 || command.empty()) {
			return false;
		}
		n->showCommands.emplace_back(event, command);
		m->noteShowCommands(n);
		return true;
	});
	// setNodePos x y (0x007b08e0: the active node, slot 0xcc; Remaster's HudRotation.con moves its sides with it).
	bindMethod(console, "HudBuilder.setNodePos", access, [active](int x, int y) {
		if (Node* n = active()) {
			n->x = x;
			n->y = y;
		}
		return true;
	});
	// setNodeSize w h (0x007b0a10: the node made last, slot 0xc8).
	bindMethod(console, "HudBuilder.setNodeSize", access, [active](int w, int h) {
		if (Node* n = active()) {
			n->w = w;
			n->h = h;
		}
		return true;
	});

	// --- Buttons and mouse-over nodes ---
	bindMethod(console, "HudBuilder.setButtonNodeMouseArea", access, [active](int x, int y, int w, int h) {
		Node* n = active();
		if (!n || n->type != kButton) {
			return false;
		}
		n->mouseArea = true;
		n->area[0] = x;
		n->area[1] = y;
		n->area[2] = w;
		n->area[3] = h;
		return true;
	});
	bindMethod(console, "HudBuilder.setButtonNodeAltConCmd", access, [active](std::string command, int event) {
		Node* n = active();
		if (!n || n->type != kButton || event < 0 || event > 3) {
			return false;
		}
		n->altCommands.emplace_back(event, command);
		return true;
	});
	bindMethod(console, "HudBuilder.setButtonNodeDebug", access, [active](bool debug) {
		Node* n = active();
		if (!n || n->type != kButton) {
			return false;
		}
		n->buttonDebug = debug;
		return true;
	});
	bindMethod(console, "HudBuilder.setMouseOverNodeConCmd", access, [active](std::string command, int event) {
		Node* n = active();
		if (!n || n->type != kMouseOver || event < 0 || event > 3) {
			return false;
		}
		n->mouseOverCommands.emplace_back(event, command);
		return true;
	});

	// --- Pictures, text, bars ---
	bindMethod(console, "HudBuilder.setPictureNodeBorder", access, [active](int left, int top, int right, int bottom) {
		if (Node* n = active()) {
			n->pictureBorder[0] = left;
			n->pictureBorder[1] = top;
			n->pictureBorder[2] = right;
			n->pictureBorder[3] = bottom;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeBorderColor", access, [active](float r, float g, float b, float a) {
		if (Node* n = active()) {
			n->pictureBorderColor[0] = r;
			n->pictureBorderColor[1] = g;
			n->pictureBorderColor[2] = b;
			n->pictureBorderColor[3] = a;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setPictureNodeCenterPoint", access, [active](int x, int y) {
		if (Node* n = active()) {
			n->centerSet = true;
			n->center[0] = x;
			n->center[1] = y;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setTextNodeOutLine", access, [active](std::string font) {
		Node* n = active();
		if (!n || n->type != kText) {
			return false;
		}
		n->outlineFont = font;
		return true;
	});
	bindMethod(console, "HudBuilder.setTextNodeOutLineOffset", access, [active](float x, float y) {
		Node* n = active();
		if (!n || n->type != kText) {
			return false;
		}
		n->outlineOffset[0] = x;
		n->outlineOffset[1] = y;
		return true;
	});
	bindMethod(console, "HudBuilder.setTruncate", access, [active](bool truncate) {
		Node* n = active();
		if (!n || n->type != kText) {
			return false;
		}
		n->truncate = truncate;
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeBorder", access, setBorder);
	bindMethod(console, "HudBuilder.setBarNodeIncreaseShow", access, [active](int on) {
		if (Node* n = active()) {
			n->barIncreaseShow = on != 0;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeSnapDir", access, [active](bool on) {
		if (Node* n = active()) {
			n->barSnapDir = on;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setBarNodeRound", access, [active](int mode, float w, float h) {
		if (Node* n = active()) {
			n->barRound = mode;
			n->barRoundSize[0] = w;
			n->barRoundSize[1] = h;
		}
		return true;
	});
	bindMethod(console, "HudBuilder.setOccupiedNodeData", access, [active](int data) {
		Node* n = active();
		if (!n || n->type != kOccupied) {
			return false;
		}
		n->occupiedData = data;
		return true;
	});
	bindMethod(console, "HudBuilder.setOccupiedNodePosVariable", access, [active](int axis, std::string variable) {
		Node* n = active();
		if (!n || n->type != kOccupied || axis < 0 || axis > 1 || variable.empty()) {
			return false;
		}
		n->posVariables[axis] = variable;
		return true;
	});

	// --- Object markers (0x007af210..0x007af440 -> Bf2ObjectMarkerNode's slots) ---
	const auto marker = [active]() -> Node* {
		Node* n = active();
		return n && n->type == kObjectMarker ? n : nullptr;
	};
	bindMethod(console, "HudBuilder.setObjectMarkerNodeTexture", access, [marker](int index, std::string texture) {
		Node* n = marker();
		if (!n || index < 0 || index >= 4) {
			return false;
		}
		n->markerTextures[index] = texture;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeTextureSize", access, [marker](int index, int w, int h) {
		Node* n = marker();
		if (!n || index < 0 || index >= 4) {
			return false;
		}
		n->markerSizes[index][0] = static_cast<float>(w);
		n->markerSizes[index][1] = static_cast<float>(h);
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeObjects", access, [marker](int count) {
		Node* n = marker();
		if (!n || count < 0) {
			return false;
		}
		n->markerObjects = count;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeLockOnType", access, [marker](int type) {
		Node* n = marker();
		if (!n) {
			return false;
		}
		n->lockOnType = type;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeWeapon", access, [marker](int weapon) {
		Node* n = marker();
		if (!n || weapon < 0) {
			return false;
		}
		n->markerWeapon = weapon;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeRC", access, [marker](int on) {
		Node* n = marker();
		if (!n) {
			return false;
		}
		n->markerRange = on != 0;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeLockText", access, [marker](bool on, std::string prefix) {
		Node* n = marker();
		if (!n) {
			return false;
		}
		n->lockText = on;
		n->lockTextPrefix = prefix;
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectMarkerNodeLockTextOffset", access, [marker](int x, int y) {
		Node* n = marker();
		if (!n) {
			return false;
		}
		n->lockTextOffset[0] = static_cast<float>(x);
		n->lockTextOffset[1] = static_cast<float>(y);
		return true;
	});
	bindMethod(console, "HudBuilder.addObjectMarkerNodeLockTextNode", access, [m, marker](std::string name) {
		Node* n = marker();
		Node* label = m->find(name);
		if (!n || !label) {
			return false;
		}
		n->lockTextNodes.push_back(label);
		m->setActive(n); // the marker stays the node being built
		return true;
	});

	// --- The maps' and selection nodes' settings, kept ---
	bindMethod(console, "HudBuilder.createMiniMapNode", access,
		[m](std::string parent, std::string name, int x, int y, int w, int h) {
			return m->create(kMiniMap, parent, name, x, y, w, h) != nullptr;
		});
	const auto keep = [&console, m](const char* method) {
		bindMethod(console, std::string("HudBuilder.") + method, access, [m, method](std::string value) {
			float a = 0, b = 0;
			std::sscanf(value.c_str(), "%f/%f", &a, &b);
			m->setSetting(std::string("HudBuilder.") + method, {a, b, 0, 0});
			return true;
		});
	};
	keep("setCommanderSize");
	keep("setCommanderPos");
	bindMethod(console, "HudBuilder.setZoomIcons", access, [m](bool on) {
		m->setSetting("HudBuilder.setZoomIcons", {on ? 1.0f : 0.0f, 0, 0, 0});
		return true;
	});
	bindMethod(console, "HudBuilder.setCPFont", access, [m](std::string font) {
		m->setSetting("HudBuilder.setCPFont", {});
		m->setString("HudBuilder.CPFont", font);
		return true;
	});
	bindMethod(console, "HudBuilder.setCPFontColor", access, [m](float r, float g, float b, float a) {
		m->setSetting("HudBuilder.setCPFontColor", {r, g, b, a});
		return true;
	});
	bindMethod(console, "HudBuilder.setAlphaMask", access, [m](std::string texture) {
		m->setString("HudBuilder.AlphaMask", texture);
		return true;
	});
	bindMethod(console, "HudBuilder.setObjectSelectionNodePointerSize", access, [m](int w, int h) {
		m->setSetting("HudBuilder.setObjectSelectionNodePointerSize", {static_cast<float>(w), static_cast<float>(h), 0, 0});
		return true;
	});
	// newLayer (0x007ad480): the builder's offset (+0xc, +0x10) back to 0.
	bindMethod(console, "HudBuilder.newLayer", access, [] { return true; });

	// --- HudManager's settings (the HUD manager's slots from 0x0075e732) ---
	using Pointer = HudManager::Pointer;
	for (const auto& [method, kind] : std::vector<std::pair<std::string, Pointer>> {{"setMouseTextureEmpty", Pointer::Empty},
			 {"setMouseTextureFull", Pointer::Full}, {"setMouseTextureArtillery", Pointer::Artillery},
			 {"setMouseTextureUAV", Pointer::Uav}, {"setMouseTextureSupply", Pointer::Supply},
			 {"setMouseTextureMoveTitan", Pointer::MoveTitan}, {"setMouseTextureOrbitalStrike", Pointer::OrbitalStrike}}) {
		const Pointer which = kind;
		bindMethod(console, "HudManager." + method, access, [m, which](std::string texture) {
			m->setPointerTexture(which, texture);
			return true;
		});
	}
	bindMethod(console, "HudManager.setPointerSize", access, [m](int w, int h) {
		m->setPointerSize(static_cast<float>(w), static_cast<float>(h));
		return true;
	});
	for (const char* method : {"setCommSize", "setCommPos", "setCommMousePos", "setSpottedMenuSize", "setSpottedMenuPos",
			 "setSpottedMousePos"}) {
		const std::string name = method;
		bindMethod(console, "HudManager." + name, access, [m, name](int a, int b) {
			m->setSetting("HudManager." + name, {static_cast<float>(a), static_cast<float>(b), 0, 0});
			return true;
		});
	}
	for (const char* method : {"setCommMouseSensitivity", "setPointerMouseSensitivity"}) {
		const std::string name = method;
		bindMethod(console, "HudManager." + name, access, [m, name](int value) {
			m->setSetting("HudManager." + name, {static_cast<float>(value), 0, 0, 0});
			return true;
		});
	}
	for (const char* method : {"setMaximumNrOfCPs"}) {
		const std::string name = method;
		bindMethod(console, "HudManager." + name, access, [m, name](int value) {
			m->setSetting("HudManager." + name, {static_cast<float>(value), 0, 0, 0});
		});
	}
	for (const char* method : {"setSpottedAngle", "setTargetTop"}) {
		const std::string name = method;
		bindMethod(console, "HudManager." + name, access, [m, name](float value) {
			m->setSetting("HudManager." + name, {value, 0, 0, 0});
		});
	}
	for (const char* method : {"setPaint", "setUpdate", "setDisplayControlpoints", "setDisplayTickets", "setMapStatic"}) {
		const std::string name = method;
		bindMethod(console, "HudManager." + name, access, [m, name](bool value) {
			m->setSetting("HudManager." + name, {value ? 1.0f : 0.0f, 0, 0, 0});
		});
	}
	bindMethod(console, "HudManager.addTextureAtlas", access, [m](std::string atlas) { m->setString("HudManager.TextureAtlas", atlas); });

	// --- Minimap (0x0076f773..0x00770017) ---
	// setZoom and the map's own zoom event (the map node's 0x007918d0:
	// MapZoom stepped, MapStatic) step the same index.
	bindMethod(console, "Minimap.setZoom", access, [m] { m->cycleMapZoom(); });
	bindMethod(console, "Minimap.setPaintKit", access, [m](int kit) { m->togglePaintKit(kit); });
	bindMethod(console, "Minimap.setPaintAllKits", access, [m] { m->paintAllKits(); });
	bindMethod(console, "Minimap.setPaintVehicle", access, [m](int kind) { m->togglePaintVehicle(kind); });
	bindMethod(console, "Minimap.setPaintAllVehicles", access, [m] { m->paintAllVehicles(); });
	bindMethod(console, "Minimap.setCurrOrderList", access, [m](int list) {
		m->setSetting("Minimap.setCurrOrderList", {static_cast<float>(list), 0, 0, 0});
	});
	bindMethod(console, "Minimap.setFullScreenZoom", access, [m](int zoom) {
		m->setSetting("Minimap.setFullScreenZoom", {static_cast<float>(zoom), 0, 0, 0});
	});
	bindMethod(console, "Minimap.toggleShowKits", access, [m] {
		m->setSetting("Minimap.showKits", {m->setting("Minimap.showKits")[0] != 0 ? 0.0f : 1.0f, 0, 0, 0});
	});
	bindMethod(console, "Minimap.setCommanderOffset", access, [m](std::string value) {
		float a = 0, b = 0;
		std::sscanf(value.c_str(), "%f/%f", &a, &b);
		m->setSetting("Minimap.setCommanderOffset", {a, b, 0, 0});
	});
	bindMethod(console, "Minimap.setSourceBlend", access, [m](int blend) {
		m->setSetting("Minimap.setSourceBlend", {static_cast<float>(blend), 0, 0, 0});
	});
	bindMethod(console, "Minimap.setDestinationBlend", access, [m](int blend) {
		m->setSetting("Minimap.setDestinationBlend", {static_cast<float>(blend), 0, 0, 0});
	});
	bindMethod(console, "Minimap.setFilterColor", access, [m](float r, float g, float b, float a) {
		m->setSetting("Minimap.setFilterColor", {r, g, b, a});
	});
}

} // namespace dice::hfe::hud
