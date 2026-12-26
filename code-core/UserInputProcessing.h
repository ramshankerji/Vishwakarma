// Copyright (c) 2025-2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

/*
Application Behaviour :

Main philosophy is that Input processing shall be agnostic to Operating System. 
So Windows App, Linux App, Mac App all will share the logic, leading to consistent behaviour on all platforms.
Their respective OS Layer will be only responsible for relaying the input to the correct engineering thread. 
Ex: Windows Procedure shall have sole responsibility to pass on the events to the tab in focus in current Window.
The engineering thread shall be responsible for processing / throttling it. 
Even identifying if the input is over Render Area or UI area is active tab's engineering thread job.
There must not be any mutexes between engineering thread and render thread since render thread picks up the 
camera state every frame,it will pick the latest value eventually. 1 frame delay is acceptable.
Engineering thread may be doing further processing like LOD adjustment etc. once it has updated the camera state variables.

Humans are in general limited by speed of physical movements. 
A real user can't be expected to realistically provide >200 keyboard input per second. Or >100 clicks per second.
A user could be typing 1 field at a time only. Though engineering threads may take >1 seconds to process all data.
This is why we have global input receiver, whereas all engineering threads pick up their relevant tasks.

In windows OS, the thread creating the UI Window gets the windows messages ( mouse keyboard etc.) of that window.
To keep it simple, all UserVisible windows are created by Main Thread only.
Main thread is also responsible for routing the windows messages to the correct engineering thread.
Main thread is also responsible for tab extraction / view extraction / resize / move / minimize / maximize etc.
Remember main thread is not doing any heavy lifting. It just routes the messages to correct engineering thread.

Gotcha to remember:
If user presses Left Mouse button and keep it pressed, than user presses Right mouse button and keep it pressed, 
the OS does not automatically release and fire the left mouse button UP! 
If another user disconnects the USB mouse after both buttons were kept pressed, we totally lost the mouse UP events.
This is why we must handle the device disconnect events and reset all button states in all tabs of all windows. ;-)

If we use a single global queue with "Target Tab IDs," 
we will run into a classic concurrency problem called Head-of-Line Blocking. 
Hence all tabs get their own input queues. Main thread simply routes the messages to correct tab's queue.

*/


// Thread-Safe Queue for Inter-Thread Communication 

#pragma once
#include <cstdint>
enum class ACTION_TYPE : uint16_t { // Specifying uint16_t ensures that it is of 2 bytes only.
    // Remember this could change from software release to software release.
    // Hence these values shall not be persisted to disc or sent over network.
    // They are for internal thread coordination purpose only.

	// Keyboard Actions [ 0 to 100 reserved for keyboard actions ]
    KEYDOWN = 0, //Sent when a key is pressed down.
    KEYUP = 1, //Sent when a key is released.
    CHAR = 2, //Sent when a character is input(based on keyboard layout and modifiers).
    DEADCHAR = 3,  //Sent for dead keys(accent characters used in combinations).
    SYSKEYDOWN = 4, //Sent when a system key(e.g., Alt or F10) is pressed.
    SYSKEYUP = 5, //Sent when a system key is released.
    SYSCHAR = 6, //Sent when a system key produces a character.
    SYSDEADCHAR = 7, //Sent for dead characters with system keys.
    UNICHAR = 8, //Used to send Unicode characters(rarely used; fall-back for WM_CHAR with Unicode).
    SYNC_MODIFIERS = 9, //Sent on focus/tab change to clear or re-sync Ctrl/Shift/Alt on a tab's engineering thread.

	// Mouse Actions within applications [ 101 to 150 reserved for mouse actions in client area ]
    MOUSEMOVE = 101, //Mouse moved over the client area.
    LBUTTONDOWN = 102, //Left mouse button pressed.
    LBUTTONUP = 103, //Left mouse button released.
    LBUTTONDBLCLK = 104, //Left button double - clicked.
    RBUTTONDOWN = 105, //Right mouse button pressed.
    RBUTTONUP = 106, //Right mouse button released.
    RBUTTONDBLCLK = 107, //Right button double - clicked.
    MBUTTONDOWN = 108, //Middle mouse button pressed.
    MBUTTONUP = 109, //Middle mouse button released.
    MBUTTONDBLCLK = 110, //Middle button double - clicked.
    MOUSEWHEEL = 111, //Mouse wheel scrolled(vertical).
    MOUSEHWHEEL = 112, //Mouse wheel scrolled(horizontal).
    XBUTTONDOWN = 113, //XButton1 or XButton2 pressed(usually thumb buttons).
    XBUTTONUP = 114, //XButton1 or XButton2 released.
    XBUTTONDBLCLK = 115, //XButton1 or XButton2 double - clicked.

	// Mouse action in Non-Application areas. [ 151 to 200 reserved for mouse actions in non-client area ]
    NCMOUSEMOVE = 151, //Mouse moved over title bar, border, etc.
    NCLBUTTONDOWN = 152, //Left button down in non - client area.
    NCLBUTTONUP = 153, //Left button up in non - client area.
    NCLBUTTONDBLCLK = 154, //Double click in non - client area.
    NCRBUTTONDOWN = 155, //Right button down in non - client area.
    NCRBUTTONUP = 156, //Right button up in non - client area.
    NCRBUTTONDBLCLK = 157, //Double click in non - client area.
    NCMBUTTONDOWN = 158, //Middle button down in non - client area.
    NCMBUTTONUP = 159, //Middle button up in non - client area.
    NCMBUTTONDBLCLK = 160, //Double click in non - client area.
    NCXBUTTONDOWN = 161, //X button down in non - client area.
    NCXBUTTONUP = 162, //X button up in non - client area.
    NCXBUTTONDBLCLK = 163, //Double click in non - client area.

    CAPTURECHANGED = 51, //Sent when a window loses mouse capture (e.g., during drag, mouse released outside).
    // We are not yet going for High-precision input. Latter on when we develop snapping mechanism, we may use this.
    INPUT = 52, //For high-precision input (e.g., games), use WM_INPUT after calling RegisterRawInputDevices.

    // Numbers between 0x400 ( = 1024 ) to 0x7FFF ( = 32767 ) are allocated to WM_USER by windows.
    // We should be using this range only for our internal messaging needs. 
    // Whenever in future, we implement inter-process communications we will use this range only.
    // Reserving from 1024 to 10000 for Inter-Process communications.
    // 30000 to 32767 we are reserving for experiments.

    CREATEPYRAMID = 30001,
    CLOSE_TAB = 30002,
    DATA_TREE_TOGGLE_EVERYTHING = 30003,
    DATA_TREE_TOGGLE_VISIBILITY = 30004,
    CREATE_LOGICAL_OBJECT = 30005,
    DATA_TREE_TOGGLE_NODE = 30006,
    DATA_TREE_SET_ACTIVE_BRANCH = 30007,
    OPEN_INTERNAL_SUB_TAB = 30008,
    ACTIVATE_INTERNAL_SUB_TAB = 30009,
    CLOSE_INTERNAL_SUB_TAB = 30010,
    CREATE_LINE2D = 30011,
    BEGIN_LINE_CREATION2D = 30012,
    BEGIN_POLYLINE_CREATION2D = 30013,
    BEGIN_POLYGON_CREATION2D = 30014,
    BEGIN_TEXT_CREATION2D = 30015,
    BEGIN_CIRCLE_CREATION2D = 30016,
    BEGIN_ELLIPSE_CREATION2D = 30017,
    BEGIN_ARC_CREATION2D = 30018,
    BEGIN_PRIMITIVE_CREATION3D = 30019,
    IMPORT_STD_FILE = 30020, // objectId owns a heap std::wstring* with the chosen file path.
    IMPORT_DXF_FILE = 30021, // objectId owns a heap std::wstring* with the chosen file path.
    // 30022 retired: property edits & drafts now flow through PropertyPaneSnapshotChannel::commandQueue.
    ZOOM_MAX_EXTENTS = 30023,   // Fit ALL objects of the active Scene3D / Page2D in the view.
    ZOOM_FOCUS_SELECTED = 30024, // Fit the selected objects (all objects when nothing is selected).
    ZOOM_WINDOW_BEGIN = 30025,  // Arm zoom-window mode; the next 2 scene clicks define the rectangle.
    BEGIN_TRANSFORM2D = 30026,  // Arm a Page2D selection transform; x = Cad2DTransformKind.
    INTERNAL_SUB_TAB_EXTRACTED = 30027, // objectId = extracted container; hand the inline band over.
    CREATE_ASSET2D_FROM_SELECTION = 30028, // Convert the 2D selection into a Asset2DDefinition + first insert.
    BEGIN_ASSET_INSERT2D = 30029, // Arm asset-insert mode; each Page2D click places the selected asset.
    TOGGLE_AUTO_RANDOM_GEOMETRY = 30030, // Flip the tab's autoGenerateRandomGeometry flag ON/OFF.
    // Per-object hide/show in the input view's Scene3D (graphics.md, 10M plan Step 5). Each resolves
    // to one VisibilityMask bit write per affected object on the copy thread - no geometry is
    // cloned, no argument buffer rebuilt, nothing published.
    HIDE_SELECTED_OBJECTS = 30031,   // Hide the current selection in this view.
    HIDE_UNSELECTED_OBJECTS = 30032, // Hide everything in this view EXCEPT the current selection.
    HIDE_RESET_OBJECTS = 30033,      // Show everything again in this view.
    // Compose a Scene3D container into / out of the active SubTab's container set (graphics.md,
    // 10M plan Step 6). objectId = the Scene3D being added / removed; no geometry is copied - the
    // set is a list of container IDs the renderers iterate.
    ADD_CONTAINER_TO_SUBTAB = 30034,
    REMOVE_CONTAINER_FROM_SUBTAB = 30035,
    /* Snapping (website/content/software/snapping.md). One parameterised todo per world rather
    than one per snap kind: the ribbon has two dozen snap toggles and they all do the same thing to
    a different bit. x = SnapKind value, or kSnapTodoMasterSwitch / kSnapTodoOrtho for the two
    pieces of mode state that are deliberately NOT mask bits (section 12). */
    SNAP_TOGGLE_KIND2D = 30036,
    SNAP_TOGGLE_KIND3D = 30037,
    SNAP_SET_WORKPLANE = 30038,   // x = kWorkPlaneAxis{X,Y,Z}. Radio, not a toggle.
    UNDO = 30039,                 // Execute local undo on this tab's engineering thread.
    REDO = 30040,                 // Execute local redo on this tab's engineering thread.
    DELETE_SELECTED = 30041,      // Soft-delete selected 3D/2D objects in one transaction.
    BEGIN_RECTANGLE_CREATION2D = 30042,
    BEGIN_POINT_CREATION2D = 30043,
    EXPLODE_SELECTION2D = 30044,
    BEGIN_TRIM2D = 30045,
    BEGIN_EXTEND2D = 30046,
    BEGIN_DIMENSION_CREATION2D = 30047,
    BEGIN_RADIUS_DIM_CREATION2D = 30048,
    BEGIN_LEADER_CREATION2D = 30049,
    BEGIN_FILLET2D = 30050,
    BEGIN_CHAMFER2D = 30051,
    CREATE_LAYER2D = 30052,
    BEGIN_STRETCH2D = 30053,
    BEGIN_ARRAY2D = 30054,
    COMMIT_ARRAY2D = 30055,
    CANCEL_ARRAY2D = 30056,
    BEGIN_HATCH_CREATION2D = 30057,
    BEGIN_NURBS_CREATION2D = 30058,
    BEGIN_GRID2D_CREATION = 30059,
    BEGIN_REVCLOUD_CREATION2D = 30060,
    BEGIN_SPECIALTEXT_CREATION2D = 30061,
    BEGIN_TABLE_CREATION2D = 30062
};

/* x values of SNAP_TOGGLE_KIND2D / SNAP_TOGGLE_KIND3D that are not SnapKind values. Chosen above
every SnapKind so they can never collide with one. */
constexpr int kSnapTodoMasterSwitch = 100;  // F3: all object snaps off, ambient rounding stays.
constexpr int kSnapTodoOrtho = 101;         // F8: lock onto the nearest axis from the anchor.
constexpr int kSnapTodoGrid = 102;          // F7: toggle grid snap and visible grid lines.

// Bitmask carried in ACTION_DETAILS::x for ACTION_TYPE::SYNC_MODIFIERS.
constexpr int kModifierCtrlBit  = 1 << 0;
constexpr int kModifierShiftBit = 1 << 1;
constexpr int kModifierAltBit   = 1 << 2;

struct ACTION_DETAILS_OLD {
    ACTION_TYPE actionType;
    uint16_t    data1;
    uint32_t    data2;
    uint64_t    data3; //In case data3 is a pointer, data2 will store the size of bytes stored in data3.
};

enum class INPUT_SOURCE {
    MOUSE,
    KEYBOARD,
    SYSTEM
};

// Raw data container to pass from WndProc to Engineering Thread
struct ACTION_DETAILS {
    ACTION_TYPE actionType; // e.g., MOUSE_MOVE, KEY_DOWN, RESIZE
    INPUT_SOURCE source;
    
    // Raw Data Fields
    int x;       // Mouse X or Key Code
    int y;       // Mouse Y or Modifier Flags
    int delta;   // Scroll wheel delta
    uint64_t objectId = 0; // Optional engineering object ID for system actions.
    uint64_t auxValue = 0; // Optional extra payload (e.g. property value bits for MODIFY_OBJECT_PROPERTY).
    uint64_t timestamp; // Time of event (crucial for accurate physics/throttling)
    
    // Window/View context (if needed by logic)
    // uint64_t windowID; 
};
