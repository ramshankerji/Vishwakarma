---
title: "Changelog"
description: "A friendly, chronological record of updates, features, and fixes in Mission Vishwakarma."
weight: 20000
layout: "section"
---

# Project Changelog

Welcome to the **Mission Vishwakarma** changelog! Below is a comprehensive record of all changes, updates, and developments, compiled directly from our project history and styled for quick reading.

## Saturday, December 26, 2026

* **9:49 PM** - Max Vibecodeing!!! Hatch2D, Array2D, Nurbs2D, Table2D, Grid2D, Paragraph2D, RevCloud coded. Time to debug. `(620839d)`
* **3:48 PM** - Add VishwakarmaExtensions submodule, Interoperability-SYNC scaffold, and remove proprietary format UI/bundling `(7313a7d)`
* **3:22 PM** - Stretch enabled in Page2D now. `(f176499)`
* **3:04 PM** - isClosed on polyline implemented. `(d7c5b7c)`
* **2:36 PM** - Direct numeric input in Page2D objects creation. `(41dd9b6)`
* **8:16 AM** - Update launcher-release.json (Mantar v2) `(fe199bf)`
* **7:16 AM** - 12 bit HDR colors, Dimensions/Leaders, Fillet/Chamfer implemented. Uninstall imprvements. `(f0e406d)`
* **5:52 AM** - Selection imprvements. New Rectangel object type. `(034dea7)`

## Friday, December 25, 2026

* **1:14 PM** - UI Polish of Ribbon. `(a9695e3)`

## Thursday, December 24, 2026

* **7:28 PM** - Some release pipeline fixes. `(995c4d9)`
* **11:47 AM** - Pre Alpha launch polish round 3. `(f73e785)`
* **5:57 AM** - Streamline tab appearances and behaviours. `(da065c9)`

## Wednesday, December 23, 2026

* **1:09 AM** - Agents memory updates. `(f905130)`
* **12:52 AM** - Missing Icons added. `(6eaa875)`
* **12:36 AM** - Finalize v2 Jantar/Mantar launcher, setup, and persistent release pipeline `(6398ca3)`

## Tuesday, December 22, 2026

* **8:10 AM** - Final Jantar/Mantar name introduced. Streamlining release. `(3ab23f6)`

## Friday, December 18, 2026

* **12:18 AM** - Implement v2 Chrome-style launcher, flat version folders, and dual-channel updater `(6696b2a)`

## Thursday, December 17, 2026

* **9:01 AM** - Pre launch misc fixes round 2. `(ea3e42b)`

## Tuesday, December 15, 2026

* **11:36 PM** - GitActions upgrades by Gemini 4 Neon. Misc. improvemetns. `(95e5870)`
* **9:00 PM** - Switch crypto from OpenSSL to wolfSSL, upgrade to Ed448 + RSA-4096, rotate signing keys `(092bf5e)`

## Wednesday, December 9, 2026

* **11:58 PM** - AGPLv3 Upgrade! Let's Go. ;). Proceeding towards our initial release. `(04f6639)`

## Saturday, December 5, 2026

* **9:21 AM** - Claude.md removed. Now that Agents.md only from now on. `(a17b0af)`
* **1:28 AM** - Property Pane now usable. `(70e91e8)`
* **12:15 AM** - Property Pane improvments plans and enabling works. `(c0c54e7)`

## Friday, December 4, 2026

* **9:42 PM** - Undo-Redo mostly done for local use case. `(14874c2)`

## Thursday, December 3, 2026

* **8:28 PM** - Undo-Redo preparations. `(2d94331)`

## Saturday, November 28, 2026

* **9:21 PM** - Page2D objects moved to RAM Arena. `(23b3fe6)`

## Tuesday, November 10, 2026

* **11:50 PM** - Initial planning for apple platform. 1st Commit on Mac! `(a1165dc)`

## Friday, November 6, 2026

* **11:21 PM** - Update YouTube link in footer `(4dc3acb)`

## Wednesday, September 9, 2026

* **8:41 PM** - Grid rendering in Page2D enabled. `(6c7737a)`

## Wednesday, September 2, 2026

* **6:58 PM** - Live creation/editing preview in Page2D. `(b233e51)`

## Monday, August 31, 2026

* **6:33 PM** - Merge branch 'claude/snapping-options-svg-icons-pcf2dq' `(82c3fb1)`
    > Snapping stages 2-4 and 6-8 of snapping.md section 15: Snap2D / Snap3D
    > ribbon groups, 2D and 3D snap resolution, and the 25 snap SVG icons.
* **6:01 PM** - Log(N) memoryID serach! `(7f964e2)`
* **7:08 AM** - Update snapping memory for the stages 2-8 change `(8acbc10)`
    > Records where SnapPointsForObject and the 2D gathering actually live and why
    > not where section 14 said, the two-mask decision, the ribbon's first latched
    > controls, and the three host-runnable tests in validations/snap - including
    > the aperture-ladder trap that made the first version of the section 5 test
    > fail for the wrong reason.
    > Claude-Session: https://claude.ai/code/session_01CzB2hogmH6WPJ62o7SCzRv
* **7:07 AM** - Implement snapping: Snap2D / Snap3D ribbon groups, 2D and 3D resolution `(213833b)`
    > Builds stages 2-4 and 6-8 of snapping.md section 15 on top of the stage-1
    > ambient grid, plus the closed-form half of stage 11 and the F3/F8 keys of
    > stage 13. Section 19 is new and records every deliberate deviation.
    > Snap core (Snap.h / Snap.cpp). SnapKind, SnapPoint, SnapResult, SnapContext,
    > the 32-bit mask and the priority/aperture ladder, and SnapCandidateSet - the
    > section 5 resolution rule: descending priority, first level with a hit wins,
    > distance breaking ties only within a level. The naive "nearest inside its own
    > radius" comparison is what this exists to avoid; with apertures widening as
    > priority falls it would make a grid point at 20 px beat an endpoint at 10 px.
    > Also Scene3DAmbientStepM, the metres-not-millimetres sibling of the 2D step.
    > Stays free of graphics headers, so it compiles and is tested on any host.
    > Ribbon. New Snap2D subgroup under 2D Basic and Snap3D under 3D Basic, 24
    > commands in all. These are the ribbon's first LATCHED controls: AllUIControls
    > rows were all momentary, so UIColors gains actionLatchedBackground and the
    > draw loop a latched branch. What each button means lives once, in
    > kSnapCommandBindings, read both by the click dispatcher and by the highlight,
    > so the two cannot drift. Snap3D sits before the Views run, which already
    > overflows the right window edge at 1080p.
    > Settings per DATASETTAB, as asked: two atomic masks (2D and 3D genuinely
    > disagree - a Member End has no 2D meaning), master switches and ortho flags.
    > The work plane went to Viewport instead, beside that view's camera, because
    > section 9 requires it: a view will host several Scene3D containers at once.
    > Not persisted; that is stage 5.
    > Page2D. Full resolution at the existing chokepoint, so all nine tool call
    > sites inherit it unchanged and selection keeps the raw mapping per locked
    > decision 14. Per-record snap points from the section 7 table, plus
    > intersection, perpendicular and tangent derived over a bounded near-set.
    > Circles take closed forms; ellipses take a bounded sample-and-bisect. The
    > conic parameterisation matches Shader2D_CurveVertex.hlsl exactly - a snap
    > point the renderer does not draw on the curve is a defect the user sees.
    > Scene3D. The chokepoint splits per section 3: Scene3DFocalPointFromInput
    > keeps the focal-plane math for Zoom Window, and placement now resolves onto an
    > explicit work plane. That fixes the defect the memory called the sharpest in
    > the app - placing from two camera angles gave two different depths.
    > SnapPointsForObject covers all fifteen 3D types, exports authored coordinates
    > and lets the caller compose Placement3D, mirroring GeometryForObject.
    > Hover marker with the kind's own glyph and a 400 ms label, published one-way
    > under the CameraState contract. Resolution is coalesced to once per input
    > drain, and suspended while the camera is being driven, per section 8.
    > Tests that need no Windows build, in validations/snap: the resolution rule and
    > both ambient ladders; the 2D conic geometry against hand-computed cases, with
    > the code under test included VERBATIM from RenderPage2D.cpp so it cannot drift;
    > and the solids' edge/face tables as pure combinatorics. That last one caught a
    > real defect - the cuboid face lists were sets rather than cycles.
    > Not built, and listed as such in the doc: settings persistence, the right-click
    > palette, the 3D GPU broad phase (Stage A is a CPU scan), X/Y/Z axis
    > constraints, Parallel, snap-from-object, and F9/F10/F11.
    > Claude-Session: https://claude.ai/code/session_01CzB2hogmH6WPJ62o7SCzRv
* **6:17 AM** - Add SVG icons for the 2D/3D snapping options `(2cabdcc)`
    > snapping.md section 13 gives every snap kind a ribbon toggle and a
    > right-click palette button, and notes that all of that artwork is still
    > to be drawn. This adds the 25 icons, following the existing convention:
    > website/static/SVGIcons/icon_<id>_<slug>.svg with a unique 10-digit id,
    > registered in SVGIconManifest.h in numerical order so the pre-build
    > svg_icon_embedder.py compiles them in.
    > Coverage, all from the design document:
    > - section 6 snap kinds: ambient grid, grid object, end, mid, center,
    > quadrant, nearest, intersection, insertion, text bounds, perpendicular,
    > parallel, tangent, member end, member mid, edge mid, face center,
    > object-defined.
    > - section 6/11 ortho, the persistent direction constraint on F8.
    > - section 13 palette and keyboard: snap-from-object, and the master
    > object-snap toggle on F3.
    > - section 9/13 work plane by normal axis: x, y, z, and oblique, the last
    > drawn dashed because it is reserved but inert in phase 1.
    > Each icon draws the geometry in the usual #2D3436 stroke and the snap
    > marker in the #0984E3 accent, reusing the drafting marker vocabulary
    > (square = end, triangle = mid, circle = center, diamond = quadrant,
    > X = intersection, hourglass = nearest) so a marker is recognisable in
    > the ribbon, in the palette and as the hover glyph.
    > Icons only. The Commands ids, translation strings, AllUIControls rows
    > and dispatch of the section 13 pipeline are not part of this change; the
    > ids allocated here are free for those commands to adopt.
    > Claude-Session: https://claude.ai/code/session_01CzB2hogmH6WPJ62o7SCzRv

## Sunday, August 30, 2026

* **10:50 AM** - CLAUDE.md to AGENTS.md migrations. `(b53f366)`

## Friday, August 28, 2026

* **10:34 PM** - ReferenceID renamed to ReferenceData and moved. `(5133e89)`
* **12:29 AM** - ID Range updateds. `(b81fc86)`

## Wednesday, August 26, 2026

* **8:52 PM** - ID System design and commentry refrenced update. `(719e0f6)`
* **11:43 AM** - Page2D migrated to META_DATA.Still not in RAMarena `(dfde9f6)`

## Tuesday, August 25, 2026

* **11:31 PM** - Page2D Documentation / Progress updates. `(84be614)`
* **7:45 PM** - Page2D Modify/Hide/Selection improvements. Page2D Page compaction. `(a24278a)`

## Monday, August 24, 2026

* **8:32 PM** - 2D world now implements Memory Paging Technique. Huge Add / File Load time reductions. `(42e5ccc)`

## Sunday, August 23, 2026

* **11:03 PM** - Page2D refactoring. OptionalProperties integrations. META_DATA improvements. `(f66e10c)`
* **10:05 AM** - git LF encoding enforced. `(0ed7481)`

## Saturday, August 22, 2026

* **11:19 PM** - Source code wrapping on mobile implemented. `(85440b3)`
* **11:12 PM** - Grid Snapping implemented. 2D now fully on double instead of float32. `(695b7a2)`
* **7:06 AM** - 5 Structural shapes (RCC Rect/Cylinder, Steel Flat/Rod/Bar) use library geometry. `(68a103a)`
* **6:08 AM** - Cylinder and Cuboid now template geometry. `(61f2524)`

## Thursday, August 20, 2026

* **11:43 PM** - Sphere is now instanced from library Geometry. Per-frame LOD selection in the compute pass. `(b8198da)`
* **10:40 PM** - Sphere geometry now unit sized, with matrix based transformation. `(e3e5a15)`

## Wednesday, August 19, 2026

* **11:15 PM** - Graphics desin do cleanups/reorganization. `(cbf2a2d)`

## Wednesday, August 5, 2026

* **9:58 PM** - Vertex size optimized to 16 bytes from 24. `(ecf89a6)`

## Monday, August 3, 2026

* **6:29 AM** - Application tab scroll fix. `(d51b073)`

## Sunday, August 2, 2026

* **9:33 PM** - Indirect-buffer right-sizing. Monitor Stats. Graphics design updates. `(bfc1d3b)`
* **4:17 PM** - Indirect buffer size reduced. `(f5eb3e1)`
* **3:17 PM** - 1 ExecuteIndirect per Viewport; cull telemetry; composed-container fix. Graphics design doc update. `(1e73205)`
* **9:03 AM** - Stats display improvements. `(a44bf50)`
* **6:42 AM** - Page2D now use Upload ring buffer. `(500e5ed)`
* **5:41 AM** - Object placement: clone-free moves, world-space property pane, schema v2. `(2390460)`

## Saturday, August 1, 2026

* **8:19 PM** - Schedule task update made fully silent. `(1d665e0)`
* **8:07 PM** - Compute Shader and Scene3D Composition. `(6eb95ba)`

## Friday, July 31, 2026

* **7:45 PM** - Per Sub-Tab visibility tracking introduced. `(be2abc4)`

## Thursday, July 30, 2026

* **7:13 AM** - World Matrix behavior optimizations. Instance redirect table is now used for world matrix updates, which reduces the number of world matrix updates and improves performance. The instance redirect table is updated only when necessary, which further optimizes the rendering process. `(b4be6f0)`

## Wednesday, July 29, 2026

* **9:02 PM** - Graphics scaling to 10M Objects design docs. Upload ring buffer implemented. `(3628e62)`

## Tuesday, July 28, 2026

* **6:50 PM** - Camera moved from tab to views. `(627c865)`

## Sunday, July 26, 2026

* **6:36 AM** - Storage Encode/Decode moved closer to their class. `(50ea716)`

## Saturday, July 25, 2026

* **12:19 AM** - System stats collection improvements. `(c9c948f)`

## Thursday, July 23, 2026

* **8:11 PM** - Chromium style tabed window behaviour done. `(1e95945)`
* **1:32 AM** - Tab 0: Application Tab implemented. `(4eaed52)`

## Tuesday, July 21, 2026

* **7:51 AM** - Design docs by Fable 5 `(690d64d)`

## Monday, July 20, 2026

* **10:00 PM** - New design document updates. `(f733b7f)`
* **2:01 PM** - Plan next Properties Pane iteration: proto-numbered property descriptors. `(da350ed)`
    > Appends the locked design to propertiesPane.md for future implementation:
    > property IDs = proto field numbers (composites unrolled to flat scalars in
    > the .proto files, breaking pre-release storage change), full PropertyKind
    > enum with phased activation, min/max ranges replacing mustBePositive,
    > property tables declared next to their structs, static_assert enforcement
    > against generated field-number constants, and the phased roadmap.
    > Claude-Session: https://claude.ai/code/session_01JLSW6rdAxZSi4h3FefSr52

## Sunday, July 19, 2026

* **8:37 AM** - Fix missing last character. `(c5354da)`
* **8:16 AM** - Branding Splash Screen 5sec. `(e269266)`
* **6:06 AM** - UI improvements `(4fba253)`
* **3:43 AM** - DirectX12 warnings cleanup. `(46cf3c7)`

## Saturday, July 18, 2026

* **8:45 PM** - Compile warnings cleanup. `(c833776)`
* **6:20 PM** - CPU Memory management fixes. `(6c0762c)`
* **1:54 PM** - WorldMatrix size growth bug fixed. `(e09d882)`
* **12:22 PM** - GPU Resource cleanup improvements. `(f4172df)`
* **6:42 AM** - Icon Atlas scalig fix. `(a4b65bb)`

## Friday, July 17, 2026

* **11:12 PM** - Server deployed. Final instrucitions. `(4b6d6f1)`
* **10:32 PM** - Telemetry server deployment preparations. `(5c456b1)`
* **5:00 PM** - Update button in UI `(0d77ea4)`
* **3:38 PM** - STAAD PRIS members import as parametric RECT/CIRC sections. `(31c8d7b)`
* **3:31 PM** - Parametric sections (RECT/CIRC/OCT/HEX) for RC beams & columns. `(7e849c4)`
* **11:35 AM** - Steel profile interoperability 1st implementation. `(ed8dce5)`
* **10:07 AM** - Steel Profile Integrated. `(4c7630b)`
* **7:43 AM** - Steel Profiles are here. `(df92e85)`

## Thursday, July 16, 2026

* **7:39 AM** - DXF Import fix(uint32 underflow!) `(1863962)`

## Wednesday, July 15, 2026

* **9:45 PM** - Build & Miscellaneous improvements. `(355d8d2)`
* **7:59 AM** - Elbow, Tee, Flange implemented. `(a3c163c)`
* **7:15 AM** - Update and Uninstaller streamlined. `(086e2d5)`
* **6:55 AM** - Local Build Order fixed. `(3ea97ff)`

## Tuesday, July 14, 2026

* **7:27 AM** - Asset2D Interoperability developed. `(522d4e2)`

## Monday, July 13, 2026

* **9:03 PM** - Codeblock width on mobile devices fixed. Graphics source code embeds removed since there are many now. `(6c6fdb9)`
* **7:24 PM** - Asset2D 1st implementation done. `(35bb966)`
* **7:05 AM** - Refactonring. Platform Agnostic codes moved. `(e2ffac0)`
* **12:53 AM** - Refactoring / Cleanup of graphics engine. `(1c99e66)`

## Wednesday, July 8, 2026

* **7:20 AM** - Per Page2D zoom/pan state implemented. `(bfa7649)`
* **6:43 AM** - Per view camera state and Sub-Tab extraction fixed. `(dd43dd5)`

## Tuesday, July 7, 2026

* **2:41 PM** - Fable Task 9:Move/Copy/Rotate/Mirror/Offset in 2D. Ellipse / Arc rotation parameter added. `(11b7687)`
* **1:45 PM** - Build Optimizations. `(c449512)`
* **12:43 PM** - Fable Task 8: Extract/Merge Tabs & Sub-Tabs(Views) `(daceb01)`
* **10:27 AM** - Page2D import error due to float32 overflow fixed. `(cd5a4e6)`
* **7:26 AM** - Zoom Window implemented. `(dc108de)`

## Monday, July 6, 2026

* **11:20 PM** - Build Time optimization. `(d18ee0c)`
* **10:54 PM** - Zoom Max and Zoom Focus button implemented. `(3b677e0)`
* **10:13 PM** - License compliance. All license files now part of Setup. `(a8f8237)`
* **9:37 PM** - Fable Task 7: Cpython integration as extension engine. `(34d1d91)`
* **9:57 AM** - Restore fonttools and pillow in GitHub Action `(cba8afd)`
    > 2nd last commit accidentally did too agressive cleanup.
* **7:53 AM** - Extension deployment in Setup fixed. `(ce081e8)`
* **7:27 AM** - SVG to Icon font processing removed. `(c62ca0b)`

## Sunday, July 5, 2026

* **7:45 PM** - Property pane implemented. `(20ce5d1)`
* **5:07 PM** - SEO by Claude. `(f35a0d1)`
* **1:27 PM** - Changelog website page and cleanups. `(ea847ed)`
* **1:07 PM** - fast\_float submodule introduced. `(3561c0b)`
    > properties pane design documentation added.
    > CrockfordBase32.h added to code-core.
* **11:26 AM** - Selection enabled in 3D and 2D environment. `(8e2dd90)`
* **6:21 AM** - Build / veersion cleanups, OpenSSL Size optimizations. `(8caae77)`
* **12:04 AM** - Fable Task 6: Imprvoment logs / telemetry server. `(e223024)`

## Saturday, July 4, 2026

* **3:22 PM** - Interoperability cleanups and reorganizations. `(ec3a917)`
* **2:11 PM** - Fable Task 5: DXF Interoperability Extension. `(8ece1f7)`
* **9:03 AM** - Fable Task 4: Python based extension system. `(a7c3d04)`
    > See design document for details.
* **7:51 AM** - Extension system design finalized: frozen CPython, IPC hardening, storage/signing. `(a50ec38)`
    > Doc updates agreed in review: AppContainer specifics (child-process ban, no
    > network capabilities), ExtensionCommunications.cpp/.h as the single host-side
    > IPC handler, Ed25519-signed extension storage verified on every lazy load,
    > PocketPy recursion ban + 1024-object cap, provenance gating for embedded
    > scripts, developer-mode friction, CPython/PocketPy as git submodules, and the
    > tonight-MVP scope at the top.
    > Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
* **7:51 AM** - PocketPy vendored as amalgamated single-file source. `(ec81847)`
    > Adds PocketPy v2.1.8 (upstream commit a2f16e5f) as its committed amalgamation
    > (pocketpy.c + pocketpy.h) directly in code-external/pocketpy, rather than as a
    > git submodule. This mirrors how SQLite is vendored: no submodule clone or
    > Python amalgamation step in CI, and the exact reviewed bytes are compiled. The
    > amalgamated source is portable C that builds on Windows/macOS/Linux via
    > compile-time #ifdefs. README.md records provenance and the upgrade procedure;
    > LICENSE is PocketPy's upstream MIT license.
    > Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>

## Friday, July 3, 2026

* **7:07 PM** - Fable Task 3: Security hardening of .std parser. `(11d0496)`
* **7:39 AM** - Fable Task 2: Printing option for 2D and 3D enabled. `(7ff97e6)`
* **12:18 AM** - Interoperability with .std file initiated. File reading working now. `(54e750d)`
* **12:17 AM** - Software Installer and Automatic Updater implemented. Fable's 1st commit! `(2bf2a27)`

## Thursday, July 2, 2026

* **9:57 PM** - OpenSSL now being build as part of static build. `(f0c671b)`
* **7:50 PM** - Add OpenSSL 4.0.1 as pinned submodule `(132313b)`

## Monday, June 29, 2026

* **7:03 AM** - Spelling corrections & Agent updates. `(d5be2b2)`

## Sunday, June 28, 2026

* **4:51 PM** - Primitive 3D shapes user modeling enabled. `(455082c)`
* **9:14 AM** - Circle, Ellipses, Arcs are here. `(a6d4e2e)`
* **7:31 AM** - Text in 2D modules now working. `(cde3991)`
* **4:02 AM** - Polygons are here. `(fc621a9)`
* **3:18 AM** - User input enabled for Line & Polyline creation. `(8570415)`
* **2:35 AM** - Line thickness improvements. `(ec5e79a)`
    > Background color improvements.
    > Zooming improvements.

## Saturday, June 27, 2026

* **9:12 PM** - Website and legal improvements. `(4e0d525)`
* **11:51 AM** - Persistance of Page2D and Lines enabled. `(b9a068e)`
* **11:05 AM** - Tree behavior and background color improvements. `(76016e6)`

## Friday, June 26, 2026

* **8:33 PM** - Complete Icon Upgrade. Thanks Gemini ! `(c52d947)`
* **4:27 AM** - Page2D MVP implemented by Codex in 1 night! `(0be9b42)`
* **4:26 AM** - AI Agents guidelines added. Source: https://github.com/multica-ai/andrej-karpathy-skills/blob/main/CLAUDE.md `(8b01c9a)`

## Thursday, June 25, 2026

* **7:17 AM** - GitHub action fix for static build. `(ce22879)`
* **6:52 AM** - Build Optimizations for External Libraries. `(3ee68f5)`
* **5:31 AM** - SVG Icons integrated into User Interface. `(091e557)`
* **5:06 AM** - 2D Rendering architecture 1st Draft. `(c67cfa1)`
* **3:48 AM** - LunaSVG integrations. `(456e539)`

## Wednesday, June 24, 2026

* **10:57 PM** - AI Generated Icons capability. `(0da930b)`

## Monday, June 22, 2026

* **7:48 AM** - Sub-tabs for Scene3D implemented. `(ec0cd72)`

## Thursday, June 18, 2026

* **7:21 PM** - Website update discipline wise. `(35988d3)`
* **6:43 PM** - Download link fixed. Code Sign warning image repositioned. `(7630094)`
* **6:17 PM** - Data Tree implemented. `(2f34e50)`
* **7:34 AM** - Active Branch in Tree selection implemented. `(6880b11)`
* **6:58 AM** - Folder, Scene3D, Scene2D container elements implemented. `(207f4e3)`

## Wednesday, June 17, 2026

* **6:28 AM** - Website Updates. `(f9d8ce0)`
* **4:40 AM** - GitHub Actions fix & Build Optimizations. `(fd6369d)`

## Tuesday, June 16, 2026

* **11:30 AM** - protoc installation in GitHub action runner. `(ec980fe)`
* **9:30 AM** - Remove x86 Reference for fontforge install. `(6d8e10e)`
* **7:56 AM** - Data Tree implemented. `(5d5432f)`

## Monday, June 15, 2026

* **9:27 PM** - Protocol buffer integrated. Initial data save and loading working. `(5bebcec)`

## Sunday, June 14, 2026

* **7:35 PM** - Initial Storage specification and SQLite source checkin. `(6473097)`

## Thursday, June 11, 2026

* **6:56 AM** - Indianization and sidebar improvements. `(4ed9158)`
* **6:40 AM** - SEO Optimization by Google Antrigravity : Gemini 3.5 Flash(Low) `(49eca1b)`
* **6:24 AM** - Website improvements. `(3d23c3a)`

## Sunday, June 7, 2026

* **6:21 AM** - Top UI Scrollbar proportioning fixed. `(3a8feac)`

## Saturday, June 6, 2026

* **10:15 PM** - UI Improvements. Build fix. `(1f15861)`

## Wednesday, June 3, 2026

* **7:48 AM** - MSDF integrated. `(d061770)`
* **1:26 AM** - MSDF font render preparation. Library integrated. `(bbf11d8)`

## Tuesday, June 2, 2026

* **7:59 AM** - Ribbon beautification. `(c98ed65)`
* **7:19 AM** - Button name shortening. `(906ec01)`

## Monday, June 1, 2026

* **7:43 AM** - UI Text shortening. `(d6daecd)`
* **6:50 AM** - Ribbon scroll enabled by Codex. `(e024c06)`
* **12:43 AM** - User Interface layout/buttons list and sequence finalized. `(f652f66)`

## Sunday, May 24, 2026

* **7:18 PM** - Font building enhancement to GitHub runner. `(4b6588d)`
* **4:49 PM** - Tab creation / closing now working. `(37fe405)`

## Saturday, May 23, 2026

* **11:34 PM** - 3D Drawing area reduced with top UI height. `(0778284)`
    > Tab closure / creation buttons added. Yet to work.
* **10:17 PM** - Active Tab now have rounded top rectangle. `(84f6977)`
* **10:09 PM** - checkout: temporary commit for worktree checkout `(87b90a5)`
* **10:01 PM** - UI Improvements. `(e0d3afe)`

## Tuesday, May 19, 2026

* **12:00 AM** - Icon font preliminary work done. Now embeding & compiling. `(cc9e806)`

## Monday, May 18, 2026

* **10:26 PM** - Shaders extracted to .hlsl files. Compiled at build time. `(817e997)`
* **8:03 AM** - Tab swtiching working. `(1eab53d)`
* **7:36 AM** - Initial default tab names provided. `(64f9b58)`

## Sunday, May 17, 2026

* **11:56 PM** - Characterset analysis and improvements. `(d1ec523)`
* **11:36 PM** - Shader Model 5.0 to 5.0 upgrade. `(09f4502)`
* **10:55 PM** - Rounded rectangle buttons, and preliminary work on UI+Multilingual texture. `(a01d02b)`

## Thursday, May 14, 2026

* **9:51 PM** - Action Bar text size fix. Now 2.5mm Always. `(ef90606)`
* **8:50 PM** - UI improvements. Double Click resize fixed. `(906e8c4)`

## Wednesday, May 13, 2026

* **11:52 PM** - Finally top action group buttons looking something good. `(3d51927)`
* **7:42 AM** - Text improvements `(35fac2c)`

## Tuesday, May 12, 2026

* **7:41 PM** - Button position updates. `(38eeafe)`
* **6:37 PM** - Removed defaultWidthPX from User Interface controls. `(634fbc5)`
* **7:42 AM** - Compiled translation file usage started. `(54829ff)`

## Monday, May 11, 2026

* **1:15 AM** - Progress towards UI `(93e4a96)`

## Saturday, May 9, 2026

* **6:07 PM** - Advances in UI Translation texts. `(a5f06a1)`

## Friday, May 8, 2026

* **9:06 PM** - Upgraded dependency to respective latest release versions. `(eb1a732)`
* **8:34 PM** - Windows aerial.ttf replaced with embedded Noto Sans Regular font. `(97851ab)`
    > 1st Commit Fully authored by Codex!
* **12:22 AM** - Noto Font files / folder added. `(2760530)`

## Thursday, May 7, 2026

* **12:43 AM** - Release build freetype linking fixed. `(3669f6b)`

## Wednesday, May 6, 2026

* **11:46 PM** - Texture processing crash fixed. `(4f515b4)`

## Tuesday, April 14, 2026

* **12:27 PM** - User Interface development work in progress. Crashing. `(a2a562a)`

## Friday, March 27, 2026

* **6:41 PM** - Basic top menu bars prepared. `(427d48c)`

## Tuesday, March 17, 2026

* **11:12 PM** - Language list finalized. `(6368caa)`
* **10:22 PM** - Initial User interface (tab only) implementation & integrations. `(9b89cbf)`

## Sunday, March 15, 2026

* **11:09 PM** - User Interface design / planning started. `(976e2ad)`
* **2:25 AM** - Command deduplication, VRAM Memory optimization and other bug fixes. `(7922cad)`

## Saturday, March 14, 2026

* **6:52 PM** - Simplified RCU publish code to process 1 tab at a time. Moved resize logic to render thead. `(aae21b0)`

## Tuesday, March 10, 2026

* **7:30 PM** - GPU VRAM Memory leak fix. `(47f97e8)`
* **3:59 AM** - Misc bug fixes and code quality improvements. `(5760244)`

## Monday, March 9, 2026

* **12:09 AM** - GPU VRAM Pages Read Copy Update mechanism implemented. Monitor migration movded from main UI thread to render thead. `(05781d5)`

## Monday, March 2, 2026

* **7:18 PM** - Code Cleanups. `(45fb4cd)`

## Sunday, March 1, 2026

* **6:44 PM** - Compiler warning cleanups. `(84b2476)`
* **4:56 PM** - Jumbo buffer replaced with immutable VRAM pages per tab architecture. Initial implementation. Code cleanups and some optimizations. `(f2c2a7f)`

## Monday, February 23, 2026

* **11:57 PM** - Initial preparations for ExecuteIndirect . PipelineStateObject and RootSignature moved from PerWindow to PerTab. `(91d0534)`

## Sunday, February 22, 2026

* **7:33 PM** - Per Object Commited resource to Jumbo Buffer committed resource implemented. Sync issues / Double buffering to be fixed. `(3bc3fc5)`

## Wednesday, February 18, 2026

* **12:36 AM** - Executable file descreption shortened. `(01255c0)`
* **12:32 AM** - Fixed basic 3d geometry elements. Removed common vertex sharing between 2 adjescent surfaces. `(b5f9011)`

## Tuesday, February 17, 2026

* **11:17 PM** - Enable dark mode for website. `(60d2456)`
* **1:23 AM** - Website improvement. `(bbffa0b)`
* **1:06 AM** - Render to texture implemented. `(dcf1fb8)`

## Sunday, February 15, 2026

* **11:14 PM** - Readme beautification ! `(f3ef18c)`
* **11:01 PM** - Fix LOC badge. `(d2af457)`
* **10:30 PM** - LOC Badge update. `(f4f6da5)`
* **9:20 AM** - Website improvements. `(fe8c306)`
* **8:10 AM** - 1. WM\_SIZE implemented. `(e128990)`
    > 2. Graphics adapter selection based on VRAM size fixed.
    > 3. objectsOnGPU moved to per tab structure from global.

## Saturday, February 14, 2026

* **4:56 PM** - std::vector changed to fixed size array for global variables allTabs and allUIWindows. `(a67c6b7)`

## Wednesday, February 11, 2026

* **11:57 PM** - Zoom/Pan/Rotate bug fixes. Monitor array changed to static size with 16 Nos. max. `(e46619d)`

## Sunday, February 8, 2026

* **7:19 PM** - Misc Code quality improvements `(848b904)`

## Saturday, February 7, 2026

* **10:59 AM** - Pan / Zoom / Scroll compleated. `(776ff04)`
* **5:48 AM** - Zoom In / Out now working. Camera now managed by Engineering. `(3ddc385)`

## Monday, February 2, 2026

* **8:15 PM** - Added abiliy to embed source files into website. Ex. graphics.md `(e0554ff)`

## Thursday, January 29, 2026

* **6:50 AM** - commandQueue missmatch handling / safeguard added. `(897c1bf)`
* **6:27 AM** - Thread shutdown partially fixed. Some cleanup. `(ffffe94)`
* **4:23 AM** - mend `(b8b3113)`
* **4:16 AM** - Shaders updated to process normals. Color format reduced from float32 to float16 `(6366058)`

## Wednesday, January 28, 2026

* **5:55 AM** - Normals added to Vertex. Shaders yet to update. `(40a644d)`

## Monday, January 26, 2026

* **7:23 PM** - mend `(857cfb9)`
* **7:18 PM** - Website Updates. `(3a4e4f9)`

## Sunday, January 25, 2026

* **7:41 PM** - Nightly build Github action added. `(b5d3d64)`
* **6:00 PM** - Made logo internal resource. Now .exe running directly. `(b619e7f)`
* **11:50 AM** - GPU Engine roadmap set. Time to get GPU Engine productionr ready. `(b968d56)`

## Monday, January 12, 2026

* **12:15 AM** - Reorganization. Moved .sln file to root of folder. `(c735ecd)`

## Tuesday, December 30, 2025

* **3:23 AM** - Spell checks ;) `(85ae0b0)`
* **3:05 AM** - Initial Multi-threaded, Multi-monitor, Multi-tabs support added. Unicode Upgrade. `(49720ea)`

## Tuesday, October 7, 2025

* **11:32 PM** - Cleanup and reorganization. `(58ca620)`

## Sunday, October 5, 2025

* **11:09 PM** - Reorganization and cleanup. `(e3b0a17)`
* **1:27 AM** - Now all basic shapes rendering. Social Links added to website. `(25353ec)`

## Saturday, October 4, 2025

* **10:33 PM** - Major refactoring. Copy and Render thread introduced. Graphics code moved out to main to respective places. `(cd9019c)`

## Monday, September 1, 2025

* **11:49 PM** - System Requirement and Legal updates. `(2927ec2)`

## Monday, August 11, 2025

* **12:46 AM** - Optional64 class work in progress. Learning Template Meta Programming. `(fa0d9a9)`

## Tuesday, August 5, 2025

* **12:41 AM** - Improvements to CPU RAM Manager. Preliminary preparation to process user inputs. `(f4d3e30)`

## Monday, July 28, 2025

* **11:10 PM** - Vertex generation added to  per frame running populate command list. `(1a270f3)`
* **1:52 AM** - Line of code badge added. `(daf7a1d)`
* **1:32 AM** - Multi threading code initial draft introduced. Yet to be implimented. `(b5527e8)`

## Wednesday, July 23, 2025

* **11:58 PM** - Initial engineering data models addded. Minor fixes to RAM manager. `(29627d1)`

## Sunday, July 20, 2025

* **11:23 PM** - Code compaction and explanatory commentary added. `(3768395)`
* **2:06 AM** - Initial support for Multi monitor detection and support. `(018a550)`
* **12:07 AM** - 2D Triangles upgraded to 3D Pyramid + Rotation. Let's go. `(be97d3c)`

## Saturday, July 19, 2025

* **4:49 AM** - One triangle to many triangles. `(2d2a034)`
* **4:11 AM** - Spellcheck. Comment Cleanup and Compaction. `(25144a4)`
* **3:30 AM** - Index Buffer Introduced. `(b7923d8)`

## Friday, July 18, 2025

* **1:22 AM** - Startup maximized. `(d3751b1)`

## Thursday, July 17, 2025

* **11:13 PM** - 1st Refactoring. GPU Management moved from main.cpp to a new file. `(2d9e380)`

## Thursday, July 10, 2025

* **1:26 AM** - libpng and zlib now compiling directly from .h & .c file. Remaining traces of freetype library removed. `(cdba96c)`

## Wednesday, July 9, 2025

* **11:31 PM** - Updated submodule libpng-code to tag v1.6.50 and change from sourcefore repositary to github repositary. `(74f16be)`

## Sunday, June 29, 2025

* **10:53 PM** - Privacy policy added and additional clarification to legal page provided. `(8753d2d)`
* **8:32 PM** - Marketing permission added to EULA. `(c597425)`

## Sunday, June 22, 2025

* **12:04 AM** - Update End User License Agreement.md `(9e0b6c5)`

## Wednesday, June 4, 2025

* **12:02 AM** - More DirectX12 explanatory comments added. Some cleanups. Many GDI Commands commented out now. `(3942cd3)`

## Tuesday, June 3, 2025

* **9:43 PM** - US Export Control explanation link added to legal.md `(87b9f21)`

## Tuesday, May 27, 2025

* **7:00 AM** - More DirectX12 added. Most of GDI Commands removed. Some still pending. `(4b6b136)`

## Wednesday, May 7, 2025

* **12:27 AM** - Spelling check graphics.md `(446fe9f)`
* **12:17 AM** - graphics.md moved to correct folder. `(9e05cc1)`
* **12:09 AM** - Create graphics.md `(dbf93b0)`
    > Graphics API page in software part of website created.

## Sunday, April 20, 2025

* **11:19 PM** - DirectX 12 introduced. Hello Triangle rendering now. GDI shall be removed latter. `(ed22cfd)`
* **10:52 PM** - DirectX12 Headers repsitary submodule added and freetype submodule moved to latest release to resolve min cmake error. `(1cf46fe)`

## Saturday, April 19, 2025

* **10:32 PM** - windows folder api-direct3d renamed to api-directx12 since 3d is just a part of direcX family. `(2623f1b)`

## Thursday, April 17, 2025

* **10:13 AM** - Minor motivational edit. `(2e949b3)`

## Friday, April 11, 2025

* **12:33 AM** - Replace incorrect total RAM in the world estimate with largest Super Computer estimate. `(dcc4446)`
* **12:17 AM** - New article on IDs added. `(573146d)`

## Tuesday, March 4, 2025

* **11:04 PM** - Added thought experiments while on train ! `(e264bf7)`

## Tuesday, February 25, 2025

* **10:58 PM** - Created Software wishlist `(b106aa7)`
    > More of a milestones to achieve. Let's Go.

## Monday, February 24, 2025

* **11:07 PM** - Website added with multiple pages and navigation pane. Now we can build the website directly on github. `(10e0d4f)`

## Monday, January 6, 2025

* **11:33 PM** - Signup Link (Google Form) added to our homepage. `(6a1b423)`

## Sunday, December 29, 2024

* **9:47 PM** - High DPI awareness set to per Monitor. However, application not updated to respond dynamically. `(b40c6c9)`
* **9:26 PM** - Build file metadata added. Version number shall be automated latter. `(335f649)`
* **9:06 PM** - Application Binary Icon configured. `(8be3cad)`

## Saturday, December 28, 2024

* **12:05 PM** - x86 removed. `(8bec984)`
* **11:54 AM** - windows.h moved to pre-compiled headers. Basic UI header preparations done. `(ec68e77)`

## Saturday, August 24, 2024

* **3:34 PM** - Our Website using static site generator HUGO implemented. `(a87a0fd)`

## Sunday, July 21, 2024

* **10:33 PM** - Dummy User interface created for Urjalekh. `(bc82a70)`

## Thursday, July 4, 2024

* **10:52 PM** - libpng integration completed. Now displaying our logo in application. `(15faca1)`

## Wednesday, July 3, 2024

* **1:04 AM** - Logo Finalized. `(59f0b0e)`

## Thursday, June 27, 2024

* **10:41 PM** - zlib and pnglib submodule added. Yet to configure properly. `(a60cd72)`

## Friday, June 21, 2024

* **6:33 AM** - We drawn our first 100 straight lines ! Preparatory work for Mouse Event handling. `(a14fdb8)`

## Wednesday, June 19, 2024

* **5:30 AM** - Text rendring using FreeType library compleated. `(8419217)`

## Friday, June 14, 2024

* **7:35 AM** - Freetype library submodule added. Our 1st Dependency. Yet to be configured. `(e2e7002)`

## Sunday, June 9, 2024

* **11:49 PM** - Flatten the windows folder heirarchy. `(06a3ed0)`
* **11:45 AM** - Milestones added. Now in active development again. `(8cdaba8)`

## Tuesday, March 19, 2024

* **2:09 AM** - Updated License and Readme. `(7199985)`

## Wednesday, November 15, 2023

* **10:05 AM** - Folder reorganization based on graphics api. etc. `(ce1c24d)`

## Saturday, September 30, 2023

* **11:06 PM** - Hello World Done. `(73d9727)`

## Thursday, August 17, 2023

* **10:17 PM** - Merge branch 'main' of https://github.com/ramubhai/Vishwakarma into main `(722f20a)`
* **10:17 PM** - Readme Updates and Issue classifications added. `(b03ce8b)`

## Tuesday, January 24, 2023

* **7:08 PM** - Update README.md `(4f59acd)`

## Tuesday, January 17, 2023

* **7:55 PM** - Reduced scope. Pivoting to educational purpose. Licensing updated. `(5fa9ba7)`

## Saturday, January 14, 2023

* **9:37 PM** - Create basis windows desktop application using Microsoft walkthough. `(958b6b8)`
* **9:36 PM** - gitignore file appended with Visual Studio template. `(8e7d506)`
* **8:19 PM** - Basic folder structure of the code added. `(e4c84d6)`

## Thursday, January 12, 2023

* **9:26 PM** - Added AGPL license and contributor terms. `(08076ee)`

## Sunday, January 8, 2023

* **7:32 PM** - Update LICENSE.md `(871b0b5)`
* **7:26 PM** - Streamlined & organized the Readme. `(70445dc)`
* **6:32 PM** - Update LICENSE.md `(746fb1d)`

## Tuesday, December 20, 2022

* **9:51 PM** - Readme formatting and minor update. `(ee4f866)`

## Sunday, November 20, 2022

* **11:07 AM** - Create LICENSE.md `(d36f164)`
* **10:54 AM** - Create .gitignore `(dcb5f9a)`
    > GITHUB suggested .gitignore file for C++ repositories.

## Friday, November 18, 2022

* **11:29 PM** - जय गणेश `(ae11aa4)`
    > India's 1st privately developed rocket Mission Prarambh (means The Beginning) launched today. That was too much of inspiration to overcome my procrastination. Friday Night Fun :-).
