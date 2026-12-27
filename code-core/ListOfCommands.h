// Copyright (c) 2026 Ram Shanker; licensed under GNU AGPL-3.0-or-later (with contributors from 2026)
// SPDX-License-Identifier: AGPL-3.0-or-later

/* This file represents the exhausting list of commands this application is designed for.
Each command is represented by a unique (randomly assigned) 32-bit integer ID.
i.e. 10 Digit number between 1000000000 and 4294967295.
The same digits are referred in the User Interface text as well as Icon directory.
Once and ID is assigned to a command, it should never be changed,
to avoid breaking external API calls, automation scripts, User Inteface Text and icon references.

All User Interface Clicks trigger a command. UI threads send the command to Engineering thread,
Engineering thread processes the data, and update the graphics / UI state as necessary.
This will also facilitate in future, Python/Web API call to run any commands in autonomous fashion.
New commands can be added in the middle of the list, since all integers are randomly assigned anyways.
*/
#pragma once
#include<iostream>
// These are exhausting list of identified action user can perform in our application.
// These actions can be triggered either by clicking buttons, or thorough automation scripts etc.
enum class Commands : uint32_t {

    PROJECT_OPEN = 2974120935,
    PROJECT_SAVE = 3662721928,
    PROJECT_PRINT = 3244059276,
    PROJECT_CLOSE = 2769288455,
    CREATE_FOLDER = 3583994253,
    CREATE_PAGE2D = 3534410448,
    CREATE_SCENE3D = 2618728952,
    FOLDER_VISIBILITY = 3165697720,
    EDIT_UNDO = 1842915037,
    EDIT_REDO = 2719384605,
    EDIT_DELETE = 3648192053,

    SEARCH_BOX = 3494793623,
    SEARCH_NORMAL = 2671908760,
    SEARCH_ADVANCED = 2256630789,
    SEARCH_PREVIOUS = 2841437047,
    SEARCH_NEXT = 3707454780,

    SELECT_ANYTHING = 4139180641,
    SELECT_PIPING = 4219872277,
    SELECT_BEAMCOLUMNS = 3535563669,
    SELECT_REINFORCEMENT = 2543903424,
    SELECT_TEMPLATES = 3207100675,
    SELECT_TEXT = 2517260761,
    SELECT_LINES = 2198107607,

    CREATE_LINE = 2785135817,
    CREATE_POLYLINE = 2752552705,
    CREATE_POLYGON = 2767081087,
    CREATE_POLYGON_TRIANGLE = 2767081088,
    CREATE_POLYGON_PENTAGON = 2767081089,
    CREATE_POLYGON_HEXAGON = 2767081090,
    CREATE_POLYGON_HEPTAGON = 2767081091,
    CREATE_POLYGON_OCTAGON = 2767081092,
    CREATE_RECTANGLE = 2768419352,
    CREATE_RECTANGLE_CENTER = 2768419354,
    CREATE_RECTANGLE_CORNERS = 2768419355,
    CREATE_LAYER2D = 2768419353,
    CREATE_CIRCLE = 2296024348,
    CREATE_ARC = 4138882481,
    CREATE_ELLIPSE = 2722806267,
    CREATE_NURBS = 2860235357,
    CREATE_TEXT = 4152948280,
    CREATE_SPECIALTEXT = 4154659874,
    CREATE_DIMENSION = 2301422498,
    CREATE_LEADER = 3591118508,
    CREATE_RADIUS = 4084964772,
    CREATE_CLOUD = 2717093139,
    CREATE_HATCH = 3831194862,
    CREATE_POINT = 3332664091,
    CREATE_ARRAY = 3084147119,
    CREATE_GRID2D = 4165978869,
    CREATE_TABLE = 3812459107,
    CREATE_ASSET2D = 3467346282,
    INSERT_ASSET2D = 3125987404, // Opens the Insert Asset pane and arms asset-insert mode.

    EDIT_COPY = 3089016617,
    EDIT_MIRROR = 3701724585,
    EDIT_OFFSET = 2230905462,
    EDIT_MOVE = 3937232917,
    EDIT_ROTATE = 2494785707,
    EDIT_STRETCH = 3661026732,
    EDIT_SCALE = 3478988798,
    EDIT_EXTEND = 3902390851,
    EDIT_TRIM = 3071435908,
    EDIT_FILLET = 3161340767,
    EDIT_CHAMFER = 2918679699,
    EDIT_EXPLODE = 3265605728, // It is the opposite of CREATE_ASSET2D.

    CREATE_VVESSEL2D = 3932640333,
    CREATE_HVESSEL2D = 2801144044,
    CREATE_EXCHANGER2D = 2689559792,
    CREATE_FILTER2D = 2434967661,
    CREATE_PUMP2D = 3554460308,
    CREATE_AIRCOOLER2D = 3432407186,
    CREATE_COMPRESSOR2D = 3483474747,
    CREATE_PIPE2D = 2840747433,
    CREATE_INSTRUMENT2D = 4085157423,
    EDIT_PARAMETER = 3320946139,

    CREATE_CUBOID = 3361645481,
    CREATE_CYLINDER = 4171461298,
    CREATE_SPHERE = 2655449631,
    CREATE_DISC = 4076425420,
    CREATE_PYRAMID = 2583278476,
    CREATE_CONE = 4194619133,
    CREATE_TORUS = 3448217138,
    CREATE_ELLIPSOID = 2585159700,
    CREATE_NURBS3D = 2533554672,
    CREATE_SWIPE2D = 2725259864,

    CUTBY_PLANE = 2686104240,
    CUTBY_POLYGON = 3878858330,
    CUTBY_PRIMITIVE = 3108688488,
    CUTBY_PART = 2775335100,
    SPLIT = 2877273443,
    EDGE_FILLET = 2900670112,
    EDGE_CHAMFER = 2510286981,
    HOLE_CIRCULAR = 2852057700,
    HOLE_RECTANGULAR = 3190847058,
    HOLE_POLYGONAL = 4019205572,

    CREATE_GRID3D = 3333840376,
    CREATE_VIEW_3D = 2667784792,
    CREATE_TEMP_CLIP = 3408573092,
    DELETE_TEMP_CLIP = 2473419054,
    VIEW3D_TYPE = 3454235754,

    HIDE_SELECTED = 2491991578,
    HIDE_UNSELECTED = 2748113010,
    HIDE_RESET = 2362776882,

    VIEW_ROTATE = 3379297168,
    VIEW_PAN = 2655962836,
    MAX_ZOOM_WINDOW = 3588339920,
    MAX_ZOOM_HEIRARCHY = 3864312238,
    MOUSE_WINDOW_ZOOM = 3570826612,
    ZOOM_MAX = 2914702845,   // Fit ALL objects of the active Scene3D / Page2D in the view.
    ZOOM_FOCUS = 3690481522, // Fit the selected objects (all objects when nothing is selected).
    ZOOM_WINDOW = 3213983172, // Arm zoom-window mode; the next 2 clicks define the rectangle to zoom onto.
    TOGGLE_AUTO_RANDOM = 3149027561, // Toggle the auto-generation of random 3D + Page2D demo shapes ON/OFF.

    VIEW_PROJECTION = 2826420556,
    VIEW_ISOMETRIC = 2633994874,
    VIEW_LEFT = 4186429141,
    VIEW_RIGHT = 2216987200,
    VIEW_FRONT = 3636155878,
    VIEW_BACK = 3882203228,
    VIEW_BOTTOM = 3177379064,
    VIEW_TOP = 3769120672,

    CREATE_STRUCTURE = 4206004955,
    CREATE_VVESSEL3D = 2846452397,
    CREATE_HVESSEL3D = 2779695561,
    CREATE_EXCHANGER3D = 3011627523,
    CREATE_FILTER3D = 3673637717,
    CREATE_PUMP3D = 3930566817,
    CREATE_AIRCOOLER3D = 3550911706,
    CREATE_COMPRESSOR3D = 3581600724,
    CREATE_PIPING3D = 3656690872,

    //Create prefix removed due to long name.
    LINE_ELEMENT_COLUMN = 2162683985,
    LINE_ELEMENT_BEAM = 3930718075,
    CONCRETE_SLAB_POLY = 3988350268,
    CONCRETE_SLAB_RECT = 3864828924,
    LINE_ELEMENT_WALL = 2734326432,
    CONCRETE_DOME = 3704887219,
    CREATE_PILE = 3039129324,

    RF_SINGLE = 2359984007,
    RF_REBAR_SET = 3553900289,
    RF_COUPLER = 3477044202,
    RF_LAP = 2783888025,   // Dropdown trigger
    RF_SURFACE_LINK = 3339406591,
    RF_SURFACE_UNLINK = 2294808815,

    PLATE_RECTANGULAR = 3631946541,
    PLATE_POLYGONAL = 2778341247,
    GRATING_POLY = 2887127434,
    BOLT_GROUP_RECT = 3063610067,
    BOLT_GROUP_CIRCULAR = 3343758252,

    CREATE_PIPING = 3483719548,
    CREATE_SPOOL = 2321563062,
    CREATE_VALVE = 3680627270,
    CREATE_ELBOW = 3996694081,
    CREATE_T = 4184007375,
    CREATE_Y = 4183995726,
    CREATE_FLANGE = 3072649185,
    CREATE_LINE_MEMBER = 3905024746,
    INSTRUMENT_PG = 2896880030,
    INSTRUMENT_TG = 2851619487,
    EDIT_EXTEND3D = 2377130800,
    EDIT_STRETCH3D = 3509948575,

    LOAD_CASE = 2718248390,
    LOAD_COMBINATIONS = 2313464443,
    LOAD_SELF_WEIGHT = 3676278939,
    LOAD_POINT = 3719457408,
    LOAD_UNIFORM = 2361768401,
    LOAD_TRAPEZOIDAL = 2574979154,
    LOAD_PRESSURE = 2681041270, // Either on Area or on a face.
    LOAD_TEMPERATURE = 2694082118,
    LOAD_TIMESERIES = 2639313125, // Fixed value with harmonics, or user defined time history.

    LOAD_WIND_IS875 = 3600999792,
    LOAD_SEISMIC_IS1893 = 4066943494,
    LOAD_SNOW_IS875 = 3085722453,

    SUPPORT_FIXED = 3276532146,// Structural / Piping Anchor
    SUPPORT_PINNED = 3133001911,
    SUPPORT_ROLLER = 2961511288,
    SUPPORT_PARTIAL = 4043003874, // Structural: Some DOF released, Piping: Spring / Guide.
    SUPPORT_FUNCTIONAL = 2704148806, // With a defined graphs of stiffness vs displacement / time / temperature etc.

    ANALYSIS_3D_FRAME = 3714475761,
    ANALYSIS_STATIC = 3019869714,
    ANALYSIS_SPECTRUM = 3827302734,
    ANALYSIS_TIME_HISTORY = 2269955686,
    ANALYSIS_THERMAL = 3899852618,

    //Concrete Design Code
    CODE_CIVIL_IS456_LSD = 4004139340,
    CODE_CIVIL_IS456_WSD = 3404812258,
    CODE_CIVIL_IS13920 = 3217166961, // Supports LSM only.
    CODE_CIVIL_IS3370 = 2808181540, // Liquid Retaining code.
    CODE_CIVIL_ACI318 = 3698545932, // American Concrete Institute code. Supports LSM only.
    CODE_CIVIL_EUROCODE2 = 2731961674, // European code for concrete. Supports LSM only.ly.
    CODE_CIVIL_GB50010 = 2852589774, // Chinese code for concrete. Supports LSM only.

    //Steel Design Code
    CODE_CIVIL_IS800_LSD = 2446377915,
    CODE_CIVIL_IS800_WSD = 3482125762,
    CODE_CIVIL_AISC360 = 3465140658,
    CODE_CIVIL_EUROCODE3 = 3753813637,
    CODE_CIVIL_GB50017 = 3601170139,

    //Mechanical Design Code
    CODE_MECH_ASME_VIII = 3811570028,

    CREATE_PAGE = 3811158475,

    GENERAL_DRAWING = 4290228579,
    GENERAL_SHEET = 2901120378,
    GENERAL_3D2DGA = 2635018789,
    GENERAL_ASSEMBLY = 2494567870,
    GENERAL_ISOMETRIC = 3736434677,
    GENERAL_TABLES = 2938400871,

    SEQUENCE_PLAY = 2281954899,
    STATUS_VISUALIZE = 2470232457,

    CREATE_BOM = 2731596223,
    REFRESH_BOM = 2229446048,
    CREATE_REPORTS = 3234551993,
    BOM_RATES = 4270694089,

    IMPORT_DXF = 3620992973,

    SCRIPT_PANNEL = 4099564531,

    PROPERTIES_PANE = 3150246791, // Right-side icon bar toggle for the object properties pane.

    SOFTWARE_UPDATE_CHECK = 3271869050, // Run the software-update check/download cycle right now.

    /* Snapping (website/content/software/snapping.md). Two independent sets because the mask is
    per world: a Page2D and a Scene3D are different containers with different drafting
    conventions, and the kinds that matter differ too. Each of these is a LATCHED toggle - the
    ribbon draws it highlighted while its bit is on - rather than the momentary buttons above.

    The icons are shared where the meaning is (an End snap looks the same in both worlds), so
    these rows name their icon explicitly instead of relying on the command-id lookup. */
    SNAP2D_TOGGLE = 2978692428,        // Master object-snap switch for the Page2D (F3).
    SNAP2D_END = 1089496252,
    SNAP2D_MID = 3172963427,
    SNAP2D_CENTER = 4119334942,
    SNAP2D_QUADRANT = 3910828614,
    SNAP2D_INTERSECTION = 3304394604,
    SNAP2D_PERPENDICULAR = 2326272722,
    SNAP2D_TANGENT = 2250238832,
    SNAP2D_NEAREST = 3556175490,
    SNAP2D_INSERTION = 2368344485,
    SNAP2D_ORTHO = 1742594271,         // Persistent direction constraint (F8), not a mask bit.
    SNAP2D_GRID = 3591827405,          // Toggle grid snap and visible grid lines (F7).
    SNAP2D_GRID_OBJECT = 3204314225,   // Snap to parametric Grid2D intersections.

    SNAP3D_TOGGLE = 2709470176,        // Master object-snap switch for the Scene3D (F3).
    SNAP3D_MEMBER_END = 2432992757,
    SNAP3D_MEMBER_MID = 2183241987,
    SNAP3D_END = 1415961681,
    SNAP3D_EDGE_MID = 2600194480,
    SNAP3D_FACE_CENTER = 2464129694,
    SNAP3D_CENTER = 2081998932,
    SNAP3D_QUADRANT = 3496196804,
    SNAP3D_OBJECT_DEFINED = 2875500550,
    SNAP3D_ORTHO = 2562133884,
    // Work plane by its normal axis. Radio behaviour, not a toggle: a screen ray needs exactly one
    // plane to resolve onto. Z (horizontal) is the default. Oblique is phase 2.
    SNAP3D_WORKPLANE_X = 2637136044,
    SNAP3D_WORKPLANE_Y = 3655861452,
    SNAP3D_WORKPLANE_Z = 1841720498,

    // Add more future actions here with gaps if needed (e.g. 0x0000E000+)

    INVALID = 0xFFFFFFFF
};
