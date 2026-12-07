cmake_minimum_required(VERSION 3.16)
project(HazorTests C CXX)

# The Hazor Burn test suite: 50 headless Boost.Test binaries over the CAM,
# geometry, document-structure, machine, GRBL and safety code -- all pure,
# all safe to run in parallel. The two that drive the real grblHAL firmware
# are NOT part of it; they are opt-in behind HAZOR_TESTS_GRBLHAL (see below).
#
# A standalone CMake project on purpose, NOT a subdirectory of the root
# build: ./scripts/build.sh builds the Hazor target alone, and this project
# compiles only the src/ sources each test needs (no OpenGL, no Widgets, no
# async job system). It LOCATES the already-built third-party libraries
# under ../3rdparty/targets -- it must never download or (re)build them --
# and compiles the vendored sources under ../3rdparty-src/ itself, the same
# way the root CMakeLists.txt does.
#
# Usage:
#   ./scripts/tests.sh            # configure + build
#   ./scripts/run-tests.sh        # ctest
#
# or, by hand:
#   cmake -S tests -B build/tests -G Ninja -DCMAKE_BUILD_TYPE=Debug
#   cmake --build build/tests
#   ctest --test-dir build/tests --output-on-failure
#
# The firmware-backed pair is a separate, deliberate step:
#   TESTS_GRBLHAL=ON ./scripts/tests.sh
#   ./scripts/run-tests.sh -L grblhal -j1

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# ITransport/MockTransport/GrblSession are Q_OBJECT; everything else here is
# plain data types, so this is a no-op for them.
set(CMAKE_AUTOMOC ON)

get_filename_component(HAZOR_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)

# Where the already-built third-party libraries live. Defaults to this
# checkout's own 3rdparty/, and honours THIRD_PARTY_DIR exactly like
# scripts/build.sh does -- a git worktree has no 3rdparty/ of its own, and the
# point of this project is to REUSE what is already compiled, never to build
# it, so pointing it at the primary checkout is the supported way to run these
# tests from a worktree.
if(NOT DEFINED THIRD_PARTY_DIR)
    if(DEFINED ENV{THIRD_PARTY_DIR})
        set(THIRD_PARTY_DIR $ENV{THIRD_PARTY_DIR})
    else()
        set(THIRD_PARTY_DIR ${HAZOR_ROOT}/3rdparty)
    endif()
endif()

# ── The firmware-backed tests are opt-in ─────────────────────────────
# unit-offline-simulation and unit-safety-oracle run the real grblHAL
# firmware, and there is exactly ONE instance of it that SimulatorEngine
# hands out. Parallel runs of the default suite were observed hanging on it:
# the RESOURCE_LOCK further down serialises those two tests against each
# other, but an instance that is never handed back still blocks whoever
# waits for it, and a hang costs the whole suite rather than one test.
#
# So they are out of the default build and out of ctest unless asked for.
# Turn them on when working on the simulator, and run them on their own:
#
#   TESTS_GRBLHAL=ON ./scripts/tests.sh
#   ./scripts/run-tests.sh -L grblhal -j1
option(HAZOR_TESTS_GRBLHAL
    "Build and register the two tests that run the real grblHAL firmware" OFF)

set(QT_TARGET_DIR ${THIRD_PARTY_DIR}/targets/linux-x86_64/qt/6.8.3/gcc_64)
set(OPENCV_CMAKE_DIR ${THIRD_PARTY_DIR}/targets/linux-x86_64/opencv/4.5.4/lib/cmake/opencv4)

list(APPEND CMAKE_PREFIX_PATH ${QT_TARGET_DIR})
find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Test)
find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs
    PATHS ${OPENCV_CMAKE_DIR} NO_DEFAULT_PATH)
# Boost.Test is header-only and comes from the system package
# (libboost-dev), not from 3rdparty/ -- nothing to build here either.
find_package(Boost REQUIRED)

set(CLIPPER2_DIR ${HAZOR_ROOT}/3rdparty-src/clipper2)
add_library(clipper2_lib STATIC
    ${CLIPPER2_DIR}/src/clipper.engine.cpp
    ${CLIPPER2_DIR}/src/clipper.offset.cpp
    ${CLIPPER2_DIR}/src/clipper.rectclip.cpp
    ${CLIPPER2_DIR}/src/clipper.triangulation.cpp
)
target_include_directories(clipper2_lib PUBLIC ${CLIPPER2_DIR}/include)

set(CAM_TEST_INCLUDES
    ${HAZOR_ROOT}/src
    ${OpenCV_INCLUDE_DIRS}
    ${Boost_INCLUDE_DIRS}
)

set(TESTS_UNIT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/unit)

enable_testing()

# ── One test, one call ───────────────────────────────────────────────
# hazor_test(<name> [SOURCES ...] [LIBS ...] [ENV "VAR=value"] [LOCK <name>])
#
# Builds tests/unit/test_<name, with - as _>.cpp plus the src/ sources it
# needs into test-<name>, and registers it with ctest as unit-<name>.
# Qt6::Core and the include paths are the same for every test, so they are
# not repeated per target; everything else is the test's own business.
#
# LOCK names a resource the test cannot share. ctest never runs two tests
# holding the same lock at once, whatever -j it was given, while the rest of
# the suite keeps running in parallel.
function(hazor_test name)
    cmake_parse_arguments(T "" "ENV;LOCK" "SOURCES;LIBS" ${ARGN})
    string(REPLACE "-" "_" stem ${name})
    add_executable(test-${name} ${TESTS_UNIT_DIR}/test_${stem}.cpp ${T_SOURCES})
    target_include_directories(test-${name} PRIVATE ${CAM_TEST_INCLUDES})
    target_link_libraries(test-${name} PRIVATE Qt6::Core ${T_LIBS})
    add_test(NAME unit-${name} COMMAND test-${name})
    if(T_ENV)
        set_tests_properties(unit-${name} PROPERTIES ENVIRONMENT "${T_ENV}")
    endif()
    if(T_LOCK)
        set_tests_properties(unit-${name} PROPERTIES RESOURCE_LOCK "${T_LOCK}")
    endif()
endfunction()

# ── Shared source groups ─────────────────────────────────────────────
# The clusters that recur across targets, named once. A group is used only
# where the test needs all of it; anything else stays explicit at the call
# site, so what a test links is still readable there.

# Clipper2-backed geometry: a target taking this must link clipper2_lib.
set(GEOM_SOURCES
    ${HAZOR_ROOT}/src/geometry/Path.cpp
    ${HAZOR_ROOT}/src/geometry/Contour.cpp
    ${HAZOR_ROOT}/src/geometry/Offset.cpp
)

# The Document -> Path bridge, for whatever resolves a live document's
# vector geometry (needs GEOM_SOURCES too).
set(GEOM_FLATTEN_SOURCES
    ${HAZOR_ROOT}/src/geometry/Flatten.cpp
    ${HAZOR_ROOT}/src/geometry/PathConvert.cpp
)

# Stage 3, generate: contours + kerf + hatch + raster/dither.
set(CAM_GENERATE_SOURCES
    ${HAZOR_ROOT}/src/cam/ToolpathBuilder.cpp
    ${HAZOR_ROOT}/src/cam/vector/ContourGen.cpp
    ${HAZOR_ROOT}/src/cam/vector/FillGen.cpp
    ${HAZOR_ROOT}/src/cam/vector/OffsetFillGen.cpp
    ${HAZOR_ROOT}/src/cam/raster/Dither.cpp
    ${HAZOR_ROOT}/src/cam/raster/RasterConvert.cpp
    ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
)

# Stage 4, optimize: applied to a built Toolpath, never inline in the
# builder. InnerFirst is Clipper2-backed (PointInPolygon).
set(CAM_PLANNING_SOURCES
    ${HAZOR_ROOT}/src/cam/planning/InnerFirst.cpp
    ${HAZOR_ROOT}/src/cam/planning/TravelOptimize.cpp
    ${HAZOR_ROOT}/src/cam/planning/OverlapRemove.cpp
    ${HAZOR_ROOT}/src/cam/planning/Estimate.cpp
    ${HAZOR_ROOT}/src/cam/planning/Placement.cpp
)

# The safety interlock plus the one interpreter that ships (GRBL):
# docs/SAFETY-LAYER.md. MachineView comes along wherever a MachineProfile
# is turned into an envelope.
set(SAFETY_SOURCES
    ${HAZOR_ROOT}/src/machine/safety/CommandGuard.cpp
    ${HAZOR_ROOT}/src/machine/safety/SafetyEnvelope.cpp
    ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCommandInterpreter.cpp
)

# A GrblSession over MockTransport. Both are Q_OBJECT, but their Q_OBJECT
# BASE classes (IDeviceSession, ITransport) are only reached transitively
# through the includes, and AUTOMOC does not follow that chain -- which is
# why both base headers are listed as sources here.
set(GRBL_SESSION_SOURCES
    ${HAZOR_ROOT}/src/controller/backends/grbl/GrblSession.cpp
    ${HAZOR_ROOT}/src/controller/backends/grbl/GrblStatusParser.cpp
    ${HAZOR_ROOT}/src/machine/controller/DeviceConsoleLog.cpp
    ${HAZOR_ROOT}/src/machine/controller/IDeviceSession.hpp
    ${HAZOR_ROOT}/src/machine/transport/ITransport.hpp
    ${HAZOR_ROOT}/src/machine/transport/MockTransport.cpp
)

# Minimal core/document sources: the established way to link Document
# without the rest of the app.
set(CORE_DOCUMENT_SOURCES
    ${HAZOR_ROOT}/src/core/Document.cpp
    ${HAZOR_ROOT}/src/core/SelectionMask.cpp
    ${HAZOR_ROOT}/src/core/LayerEffect.cpp
    ${HAZOR_ROOT}/src/core/TileManager.cpp
    ${HAZOR_ROOT}/src/core/DirtyRegion.cpp
    ${HAZOR_ROOT}/src/core/RasterLayerStorage.cpp
    ${HAZOR_ROOT}/src/core/Layer.cpp
    ${HAZOR_ROOT}/src/core/GuideManager.cpp
    ${HAZOR_ROOT}/src/core/RenderScheduler.cpp
    ${HAZOR_ROOT}/src/core/AdjustmentTypes.cpp
    ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
    ${HAZOR_ROOT}/src/core/CurvesData.cpp
    ${HAZOR_ROOT}/src/core/ColorBalanceData.cpp
    ${HAZOR_ROOT}/src/core/HueSaturationData.cpp
    ${HAZOR_ROOT}/src/renderer/DocumentCompositor.cpp
    ${HAZOR_ROOT}/src/renderer/VectorRasterPass.cpp
    ${HAZOR_ROOT}/src/engine/ShapeVectorRenderer.cpp
    ${HAZOR_ROOT}/src/engine/ShapeRenderer.cpp
    ${HAZOR_ROOT}/src/shape/ShapePresetFactory.cpp
    ${HAZOR_ROOT}/src/transform/ObjectBounds.cpp
    ${HAZOR_ROOT}/src/color/ColorProfile.cpp
    ${HAZOR_ROOT}/src/engine/ImageEngine.cpp
)

# cam::resolveJobSnapshot resolves a TEXT object through its derived glyph
# geometry (text/TextGeometry.hpp), so every target that links JobSnapshot
# needs the text subsystem too -- and with it shape/PathOps (the exact
# VectorPath conversion) and the theme sources TextLayoutEngine's selection
# drawing references. theme/ is QColor/QFont/QSettings only, no Widgets, so
# it links in these headless targets exactly as DocumentCompositor already
# does. CORE_DOCUMENT_SOURCES needs this group as well: VectorRasterPass
# reaches textgeom::visualPath and ThemeManager::instance (through
# CamStyleResolver), and ObjectBounds reaches pathops::toPainterPath.
#
# A target using this must run with QT_QPA_PLATFORM=offscreen and a
# QGuiApplication: laying text out needs the font database.
set(TEXT_GEOMETRY_SOURCES
    ${HAZOR_ROOT}/src/text/TextLayoutEngine.cpp
    ${HAZOR_ROOT}/src/text/TextRenderer.cpp
    ${HAZOR_ROOT}/src/text/TextVectorizer.cpp
    ${HAZOR_ROOT}/src/text/TextGeometry.cpp
    ${HAZOR_ROOT}/src/shape/PathOps.cpp
    ${HAZOR_ROOT}/src/shape/CurveFit.cpp
    ${HAZOR_ROOT}/src/theme/Theme.cpp
    ${HAZOR_ROOT}/src/theme/ThemeBuilder.cpp
    ${HAZOR_ROOT}/src/theme/ThemeManager.cpp
    ${HAZOR_ROOT}/src/theme/ClassicTheme.cpp
    ${HAZOR_ROOT}/src/theme/DarkerTheme.cpp
    ${HAZOR_ROOT}/src/theme/ComponentStyle.cpp
    ${HAZOR_ROOT}/src/theme/ScrollBarStyle.cpp
)

# The real shape rasterizer plus the placement writers. Linked wherever a
# test measures an object against its NATURAL base, which is derived from
# the raster's pixel size -- a fabricated raster would make those cases
# vacuous. Plain QPainter code, no GL and no Widgets.
set(SHAPE_RASTER_SOURCES
    ${HAZOR_ROOT}/src/engine/ShapeRenderer.cpp
    ${HAZOR_ROOT}/src/engine/ShapeVectorRenderer.cpp
    ${HAZOR_ROOT}/src/shape/ShapePresetFactory.cpp
    ${HAZOR_ROOT}/src/shape/ShapeLayerUpdater.cpp
    ${HAZOR_ROOT}/src/transform/ObjectBounds.cpp
)

# ── Geometry (geom_lib) ──────────────────────────────────────────────

# test_units.cpp only touches geometry/Units.hpp, which is header-only.
hazor_test(units)

# geometry/Offset -- kerf, Clipper2-backed. No Document, no Toolpath.
hazor_test(offset
    SOURCES ${GEOM_SOURCES}
    LIBS Qt6::Gui clipper2_lib)

# Contour roles and the kerf that depends on them: which contour of a part
# is a HOLE is the one fact kerf cannot derive for itself.
hazor_test(contour
    SOURCES ${GEOM_SOURCES}
    LIBS Qt6::Gui clipper2_lib)

# pathops::offsetShapes -- the EDITOR's Offset Shapes, per region rather
# than per contour. Deliberately a sibling of unit-contour above: the two
# pin the two offsets of the same geometry that must behave differently.
# Pure geometry (operands hand-authored in millimetres, no Document).
hazor_test(path-offset
    SOURCES ${HAZOR_ROOT}/src/shape/PathOps.cpp
            ${HAZOR_ROOT}/src/shape/CurveFit.cpp
    LIBS Qt6::Gui clipper2_lib)

# shape/CurveFit -- the return trip from a flattened engine result, which is
# what keeps the results above editable: a polyline in, lines and Beziers
# out. Its own target because the failure modes are the fitter's, not any
# one operation's (a rounded corner, a bent straight side, curvature
# invented out of a polygon), and are far cheaper to pin on hand-authored
# polylines.
hazor_test(curve-fit
    SOURCES ${HAZOR_ROOT}/src/shape/CurveFit.cpp
    LIBS Qt6::Gui)

# pathops::boolean / divide / cutPath -- what the AREA operations hand back
# to the document rather than whether they resolved the right area: a curved
# operand comes back curved, a straight edge stays straight to the micron,
# and the crossings the operation chose survive the refit.
hazor_test(path-boolean
    SOURCES ${HAZOR_ROOT}/src/shape/PathOps.cpp
            ${HAZOR_ROOT}/src/shape/CurveFit.cpp
    LIBS Qt6::Gui clipper2_lib)

# ── CAM stage 3, generate (cam_lib) ──────────────────────────────────

# FillGen's scanline hatch: a direct test, no Clipper2.
hazor_test(fillgen
    SOURCES ${HAZOR_ROOT}/src/geometry/Path.cpp
            ${HAZOR_ROOT}/src/cam/vector/FillGen.cpp
    LIBS Qt6::Gui)

# ContourGen is free of Document, Toolpath and Clipper2 -- kerf runs BEFORE
# it, on the Path -- so this is Path + OperationParams.
hazor_test(contourgen
    SOURCES ${HAZOR_ROOT}/src/geometry/Path.cpp
            ${HAZOR_ROOT}/src/cam/vector/ContourGen.cpp
    LIBS Qt6::Gui)

# The dither kernels, ported from MeerK40t (licenses/).
hazor_test(dither
    SOURCES ${HAZOR_ROOT}/src/cam/raster/Dither.cpp
    LIBS Qt6::Gui)

# RasterScan's traversals (+ header-only DitheredRaster) -- no Dither, no
# Document, no Toolpath.
hazor_test(rasterscan
    SOURCES ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
    LIBS Qt6::Gui)

# cam::convertRaster -- the ONE luminance -> burn-intensity implementation
# the toolpath and the Prepare Image dialog both run. Needs Dither for the
# kernels it delegates to and core/RasterProcessData for the persisted
# mode/kernel vocabulary.
hazor_test(rasterconvert
    SOURCES ${HAZOR_ROOT}/src/cam/raster/RasterConvert.cpp
            ${HAZOR_ROOT}/src/cam/raster/Dither.cpp
            ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
    LIBS Qt6::Gui)

# Exact area-box preview resampler shared by Prepare Image and Trace Image --
# verifies tone conservation, crisp integer magnification, symmetry at
# fractional zoom, sub-tile continuity and HiDPI 1:1 physical output.
hazor_test(preview-tile-resampler
    SOURCES ${HAZOR_ROOT}/src/ui/image/PreviewTileResampler.cpp
    LIBS Qt6::Gui)

# The ONE OperationParams <-> JSON formula that both the .hburn "operations"
# key and the preset library persist through. RasterProcessData comes along
# because the dither names live in rasterprocess::algorithmId() --
# deliberately one table, not two.
hazor_test(operation-io
    SOURCES ${HAZOR_ROOT}/src/operations/OperationParamsIO.cpp
            ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
    LIBS Qt6::Gui)

# ── CAM stage 4, optimize (cam_lib) ──────────────────────────────────

hazor_test(innerfirst
    SOURCES ${HAZOR_ROOT}/src/cam/planning/InnerFirst.cpp
    LIBS Qt6::Gui clipper2_lib)

hazor_test(traveloptimize
    SOURCES ${HAZOR_ROOT}/src/cam/planning/TravelOptimize.cpp
    LIBS Qt6::Gui)

# OverlapRemove is the one pass that changes WHICH lines burn rather than
# their order (a shared edge, cut once). Toolpaths are built by hand here,
# so no Document, no generator and no Clipper2.
hazor_test(overlapremove
    SOURCES ${HAZOR_ROOT}/src/cam/planning/OverlapRemove.cpp
    LIBS Qt6::Gui)

# Estimate pulls in RasterScan for its RasterSeg branch.
hazor_test(estimate
    SOURCES ${HAZOR_ROOT}/src/cam/planning/Estimate.cpp
            ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
    LIBS Qt6::Gui)

# cam/planning/Placement (the shift) and machine/jobs/JobPlacement (the
# mode's delta and planJob, the shared stage-3/4 pipeline), so it needs the
# generate and sequence stages -- no Document, no compiler.
hazor_test(placement
    SOURCES ${GEOM_SOURCES}
            ${CAM_GENERATE_SOURCES}
            ${CAM_PLANNING_SOURCES}
            ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobPlacement.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui clipper2_lib)

# ── Document -> toolpath (resolve + generate over a live Document) ───

# ObjectId identity across a document's lifetime.
hazor_test(objectid
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# cam::resolveJobSnapshot + buildToolpath over a Document.
# operations/Operation.hpp is header-only (OperationStore.cpp is not
# referenced by either, so it is deliberately left out here).
hazor_test(toolpath
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The import -> prepare -> generate half of the raster flow, through the
# same resolve/generate path: the adjustment bake in computeEffectedImage
# is the point, and that lives in core/AdjustmentTypes.cpp.
hazor_test(rasterflow
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The whole text -> geometry -> toolpath chain: textvec (glyph extraction
# through QTextLayout/QGlyphRun), textgeom (the node-level placement and
# its cache), resolve + generate, plus JobValidator for the missing-font
# warning. Requires an installed font and a QGuiApplication: it asserts the
# geometry is the one the SHAPER produced, which a fabricated outline would
# make vacuous.
hazor_test(text-geometry
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
            ${HAZOR_ROOT}/src/cam/planning/Placement.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib
    ENV "QT_QPA_PLATFORM=offscreen")

# ── Document structure: hierarchy, placement, operations ─────────────

# The structural invariants of the vector document: reparenting without
# moving the object, subtree removal clearing CAM membership, and
# Document::size changes leaving vector geometry physically where it was.
#
# ImageController itself is NOT linkable here (OpenGL, Widgets, the async
# job system), so the controller's own file-local frame-change expressions
# are restated in the test; every such case carries a negative control that
# performs the pre-fix operation and asserts it is wrong. The reparenting
# frame change is the exception, and NodeReparent.cpp is here for it: that
# one moved out of the controller into a gate of its own.
hazor_test(vector-structure
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${SHAPE_RASTER_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/transform/NodeReparent.cpp
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The STRUCTURAL half of hierarchy and selection. Unlike
# test_vector_structure.cpp, the reparenting cases drive the real
# implementation: NodeReparent needs nothing but Document and LayerTreeNode,
# which is the point of the gate having moved out of ImageController. No
# renderer either -- reparenting touches only matrix state, and
# accumulatedTransform() is arithmetic over the parent chain.
hazor_test(layer-hierarchy
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${HAZOR_ROOT}/src/transform/NodeReparent.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The GEOMETRIC half of the same subsystem: one bounding box
# (transform/ObjectBounds), one placement (shape/ShapeNodeGeometry) and one
# placement writer (transform/NodePlacement). The writer is linkable here
# precisely because the bake was moved out of ImageController, so these
# drive the real thing rather than restating it.
hazor_test(object-placement
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${SHAPE_RASTER_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/transform/NodePlacement.cpp
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# GroupRole::CompoundPath end to end: the merged job object, the per-contour
# roles, the equivalence between a part's two states, and the kerf that
# depends on all three.
hazor_test(compound-path
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${SHAPE_RASTER_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# WHO may hold an operation: a path, never a grouper
# (objops::isOperationTarget). Needs a live Document for the expansion,
# resolve + generate for the equivalence the rule rests on (naming a group
# and naming its paths are the same cut), and ProjectFileService +
# DocumentContainer for the load-time migration of a file written before the
# rule -- with operations::io behind it, which is a .cpp and not header-only.
hazor_test(operation-targets
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/controller/CommandHistory.cpp
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
            ${HAZOR_ROOT}/src/io/ProjectFileService.cpp
            ${HAZOR_ROOT}/src/operations/OperationParamsIO.cpp
            ${HAZOR_ROOT}/src/smartobject/DocumentContainer.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# Array helper arithmetic (objarray::buildPlan), subtree operation mirroring
# (objops::collectMirroredMemberships on Groups and CompoundPaths) and
# LayerTreeNode::clone() preserving shapeSpriteFootprint.
hazor_test(object-array
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${HAZOR_ROOT}/src/operations/OperationStore.cpp
            ${HAZOR_ROOT}/src/transform/ObjectArray.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# Test Generator arithmetic (testgrid::buildPlan / axisValueAt /
# applyAxisValue): millimetres and OperationParams only, same as object-array
# above -- no Document, no Qt6::Gui.
hazor_test(test-grid
    SOURCES ${HAZOR_ROOT}/src/transform/TestGrid.cpp)

# The ONE sequence claim: the Operation Flow's card order is
# Document::operations' order is the Toolpath's order is the G-code's order.
# Links both halves of that chain -- the operation Commands (header-only in
# controller/Commands.hpp, so only CommandHistory.cpp is needed), the whole
# resolve/generate/sequence stack, and GrblCompiler for the emitted S/F
# words. ProjectFileService + DocumentContainer are here for the
# save/reopen case: the order has to be PERSISTED, not re-derived.
hazor_test(operation-order
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
            ${HAZOR_ROOT}/src/cam/planning/InnerFirst.cpp
            ${HAZOR_ROOT}/src/cam/planning/TravelOptimize.cpp
            ${HAZOR_ROOT}/src/controller/CommandHistory.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/io/ProjectFileService.cpp
            ${HAZOR_ROOT}/src/operations/OperationParamsIO.cpp
            ${HAZOR_ROOT}/src/smartobject/DocumentContainer.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The two modules CanvasView delegates snapping to: snaptargets::
# SnapTargetIndex (the candidate supply) and SnapEngine (the one resolver).
# GridTypes/GuideTypes are here for the persistence case: the defaults a
# profile that has never seen these keys gets are part of the contract.
hazor_test(snapping
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${SHAPE_RASTER_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/core/GridTypes.cpp
            ${HAZOR_ROOT}/src/core/GuideTypes.cpp
            ${HAZOR_ROOT}/src/transform/SnapEngine.cpp
            ${HAZOR_ROOT}/src/transform/SnapTargets.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# ── Machine model, transport and GRBL backend ────────────────────────

# machine/profile/MachineView -- the work-space transform. Header-only
# geometry/PointUm.hpp aside, nothing else is needed.
hazor_test(machineview
    SOURCES ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui)

# machine/calibration/CalibrationHelpers -- orientation/homing math behind
# MachineCalibrationScreen: $23 mask round-trips, live draft-to-session jog
# translation, work-axis inversion under swapXY, and origin updates that
# preserve already-verified axis directions.
hazor_test(machine-calibration
    SOURCES ${HAZOR_ROOT}/src/machine/calibration/CalibrationHelpers.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Core)

# JobValidator asks MachineView for the usable work area and for the
# effective per-axis flips rather than recomposing either (a margin is a
# keep-out at the DEVICE's home corner, so which work-space edge it insets
# is the transform's answer to give). RasterScan is needed for
# cam::isScanMethodSupported(): the validator refuses a raster whose scan
# pattern has no traversal, which is the one thing it cannot answer from
# the IR alone.
hazor_test(jobvalidator
    SOURCES ${HAZOR_ROOT}/src/cam/planning/Placement.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
    LIBS Qt6::Gui)

# ITransport + MockTransport, plus TcpTransport -- which IS testable
# headlessly, and has to be: open() must start a connection and return
# instead of blocking the device thread for three seconds on a host that is
# not there (02-p0-execution-contracts.md §6), and "it did not block" is a
# claim only a test can hold. A closed port on localhost is the whole
# fixture; no listener and no hardware. SerialTransport stays out (no
# QSerialPort without a real device node), hence no Qt6::SerialPort.
hazor_test(transport
    SOURCES ${HAZOR_ROOT}/src/machine/transport/ITransport.hpp
            ${HAZOR_ROOT}/src/machine/transport/MockTransport.cpp
            ${HAZOR_ROOT}/src/machine/transport/TcpTransport.cpp
    LIBS Qt6::Network Qt6::Test)

# Spooler against a fake IDeviceSession defined in the test file --
# IDeviceSession.hpp is listed so AUTOMOC moc's its Q_OBJECT base.
hazor_test(spooler
    SOURCES ${HAZOR_ROOT}/src/machine/execution/Spooler.cpp
            ${HAZOR_ROOT}/src/machine/controller/IDeviceSession.hpp
    LIBS Qt6::Gui)

# Header-only DeviceIdentity.hpp.
hazor_test(deviceidentity)

# GrblSettings.hpp + the header-only ControllerSettingsSnapshot.hpp it
# builds -- no session, no transport.
hazor_test(grblsettings)

# GrblCompiler::compile(), which calls machine::MachineView -- no Document,
# no transport.
hazor_test(grblcompiler
    SOURCES ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
            ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui)

# The GRBL family's ICommandInterpreter alone: pure text in, CommandIntent
# out -- no guard, no session.
hazor_test(grblinterpreter
    SOURCES ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCommandInterpreter.cpp)

# GrblSession driven against MockTransport, with the guard in the path.
hazor_test(grblsession
    SOURCES ${GRBL_SESSION_SOURCES} ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui Qt6::Test)

# Both BlobDeliveryProbe (tests/cam/ -- a test-only second IJobCompiler,
# never linked into Hazor) and GrblCompiler, over the SAME Toolpath, to pin
# the abstraction-is-backend-agnostic claim.
hazor_test(blobprobe
    SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/cam/BlobDeliveryProbe.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
            ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui)

# Compiles a Toolpath, then spawns python3 to run the output through
# MeerK40t's own G-code parser (tests/cam/grbl_emulator_oracle.py) via
# QProcess -- an independent implementation reading the same bytes.
# Optional tooling: skips cleanly if python3 or the vendored tmp/meerk40t
# checkout is absent.
hazor_test(grblemulator
    SOURCES ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
            ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui)

# ── Safety layer (docs/SAFETY-LAYER.md) ──────────────────────────────

# CommandGuard's rules and state tracking through the GRBL interpreter,
# plus makeSafetyEnvelope() over a MachineProfile -- which drags in
# MachineView through MachineHardware.hpp's inline makeMachineView().
hazor_test(commandguard
    SOURCES ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui)

# The regression that keeps the interlock USABLE: real compiled jobs
# (vector, hatch, raster, a dithered photo) through the guard, asserting it
# refuses none of them. Links the whole generate + validate + compile half
# plus the safety layer.
hazor_test(safety-jobs
    SOURCES ${GEOM_SOURCES} ${CAM_GENERATE_SOURCES} ${CAM_PLANNING_SOURCES}
            ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobPlacement.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
    LIBS Qt6::Gui clipper2_lib)

# Proves the guard is IN THE PATH: every operator verb through GrblSession
# over MockTransport, asserting on the bytes.
hazor_test(safety-session
    SOURCES ${GRBL_SESSION_SOURCES} ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui Qt6::Test)

# ── CAM audit (2026-11) ──────────────────────────────────────────────
# Characterisation tests written during the CAM/GRBL audit. Each case pins
# behaviour the audit judged wrong or unguarded, so a later fix fails the
# test loudly instead of drifting silently.

# ToolpathBuilder + JobValidator + GrblCompiler + geometry::offsetPath over
# one Toolpath -- the whole pure generate/validate/compile half.
hazor_test(audit-gcode
    SOURCES ${GEOM_SOURCES} ${CAM_GENERATE_SOURCES}
            ${HAZOR_ROOT}/src/cam/planning/Placement.cpp
            ${HAZOR_ROOT}/src/core/RasterProcessData.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
    LIBS Qt6::Gui clipper2_lib)

# GrblSession + Spooler against MockTransport.
hazor_test(audit-session
    SOURCES ${GRBL_SESSION_SOURCES} ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/machine/execution/Spooler.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    LIBS Qt6::Gui Qt6::Test)

# resolveJobSnapshot() against a live Document, plus the validator and
# compiler it checks the resolved job against.
hazor_test(audit-resolve
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES}
            ${HAZOR_ROOT}/src/cam/planning/Placement.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
    LIBS Qt6::Gui ${OpenCV_LIBS} clipper2_lib)

# The whole Document -> plan -> validate -> compile -> stream chain through
# MachineController, so it links everything the other audit targets do plus
# machine/execution/ and the planning stages MachineController::plan()
# calls. Registers its own IControllerBackend (defined in the test) to get a
# GrblSession over MockTransport instead of GrblBackend's hardcoded
# SerialTransport -- which is also why Qt6::SerialPort is NOT needed here.
hazor_test(audit-lifecycle
    SOURCES ${CORE_DOCUMENT_SOURCES} ${TEXT_GEOMETRY_SOURCES}
            ${GEOM_SOURCES} ${GEOM_FLATTEN_SOURCES}
            ${HAZOR_ROOT}/src/cam/JobSnapshot.cpp
            ${CAM_GENERATE_SOURCES} ${CAM_PLANNING_SOURCES}
            ${GRBL_SESSION_SOURCES} ${SAFETY_SOURCES}
            ${HAZOR_ROOT}/src/machine/jobs/JobValidator.cpp
            ${HAZOR_ROOT}/src/machine/jobs/JobPlacement.cpp
            ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
            ${HAZOR_ROOT}/src/machine/execution/DeviceLink.cpp
            ${HAZOR_ROOT}/src/machine/execution/MachineController.cpp
            ${HAZOR_ROOT}/src/machine/execution/Spooler.cpp
            ${HAZOR_ROOT}/src/machine/controller/ControllerRegistry.cpp
            ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
    LIBS Qt6::Gui Qt6::Test ${OpenCV_LIBS} clipper2_lib)

# ── SVG import and its CSS cascade ───────────────────────────────────
# Lexbor-backed CSS for SVG import. Vendored as source under
# 3rdparty-src/lexbor/ (core + css + one port; see its PROVENANCE.md) --
# like clipper2_lib above, this project COMPILES the vendored source and
# never touches the prebuilt-artifact cache under 3rdparty/.
set(LEXBOR_DIR ${HAZOR_ROOT}/3rdparty-src/lexbor)
file(GLOB_RECURSE LEXBOR_SOURCES CONFIGURE_DEPENDS
    ${LEXBOR_DIR}/source/lexbor/core/*.c
    ${LEXBOR_DIR}/source/lexbor/css/*.c
)
if(WIN32)
    file(GLOB LEXBOR_PORT_SOURCES
        ${LEXBOR_DIR}/source/lexbor/ports/windows_nt/lexbor/core/*.c)
else()
    file(GLOB LEXBOR_PORT_SOURCES
        ${LEXBOR_DIR}/source/lexbor/ports/posix/lexbor/core/*.c)
endif()
add_library(lexbor_lib STATIC ${LEXBOR_SOURCES} ${LEXBOR_PORT_SOURCES})
target_compile_definitions(lexbor_lib PUBLIC LEXBOR_STATIC)
target_include_directories(lexbor_lib PUBLIC ${LEXBOR_DIR}/source)
if(NOT WIN32)
    target_compile_definitions(lexbor_lib PRIVATE _DEFAULT_SOURCE)
endif()
if(MSVC)
    target_compile_options(lexbor_lib PRIVATE /W0)
else()
    target_compile_options(lexbor_lib PRIVATE -w)
endif()

# shape/SvgCssStyleSheet only -- no Document, no renderer, no XML: the
# matcher is handed element descriptions directly, which is what makes the
# cascade testable without a file on disk.
hazor_test(svgcss
    SOURCES ${HAZOR_ROOT}/src/shape/SvgCssStyleSheet.cpp
    LIBS lexbor_lib)

# SvgShapeConverter::convertDocument() over SVG text written to a temp file
# -- the whole cascade as the importer actually applies it (presentation
# attribute vs stylesheet vs inline style="", inheritance down <g>, and the
# paint/length value grammar), which is a different question from
# unit-svgcss's "which declarations apply". PathOps is for the closed-flag
# and bounds derivation the converter runs on each element it emits.
hazor_test(svgimport
    SOURCES ${HAZOR_ROOT}/src/shape/SvgShapeConverter.cpp
            ${HAZOR_ROOT}/src/shape/SvgCssStyleSheet.cpp
            ${HAZOR_ROOT}/src/shape/PathOps.cpp
            ${HAZOR_ROOT}/src/shape/CurveFit.cpp
    LIBS Qt6::Gui lexbor_lib clipper2_lib)

# ── Simulation and the embedded firmware ─────────────────────────────

# The Preview's timeline: how the firmware's motion trace collapses into
# segments, and the seek that makes any instant cost the same. Pure (the
# trace is fabricated), so no firmware is built for it -- which is why this
# one stays in the default suite while unit-offline-simulation, the test
# that runs the real thing, is behind HAZOR_TESTS_GRBLHAL.
hazor_test(simulation-timeline
    SOURCES ${HAZOR_ROOT}/src/machine/simulation/SimulationTimeline.cpp
    LIBS Qt6::Gui)

# Everything below is built only with -DHAZOR_TESTS_GRBLHAL=ON (see the top
# of this file): the firmware is the shared, non-parallelisable resource
# that the default suite must not depend on.
#
# Mirrors the root CMakeLists.txt's grblhal_sim_lib: the simulated hardware
# layer from src/machine/simulator/ plus the firmware itself from
# 3rdparty/grblhal/ (fetched by scripts/build/fetch-grblhal.sh). The upstream
# source lists are included verbatim, as there, so a bumped commit picks up
# files that were added or removed.
set(GRBLHAL_DIR ${HAZOR_ROOT}/3rdparty/grblhal)
set(GRBLHAL_SIM_DIR ${HAZOR_ROOT}/src/machine/simulator)

if(HAZOR_TESTS_GRBLHAL AND EXISTS ${GRBLHAL_DIR}/grbl/grbllib.c)
    include(${GRBLHAL_DIR}/grbl/CMakeLists.txt)
    include(${GRBLHAL_DIR}/sdcard/CMakeLists.txt)

    add_library(grblhal_sim_lib STATIC
        ${GRBLHAL_SIM_DIR}/hazor_sim.c
        ${GRBLHAL_SIM_DIR}/simulator.c
        ${GRBLHAL_SIM_DIR}/driver.c
        ${GRBLHAL_SIM_DIR}/mcu.c
        ${GRBLHAL_SIM_DIR}/serial.c
        ${GRBLHAL_SIM_DIR}/eeprom.c
        ${GRBLHAL_SIM_DIR}/grbl_eeprom_extensions.c
        ${GRBLHAL_SIM_DIR}/grbl_interface.c
        ${GRBLHAL_SIM_DIR}/fs_posix.c
        ${GRBLHAL_SIM_DIR}/sim_trace.c
        ${GRBLHAL_SIM_DIR}/platform_linux.c
    )
    target_include_directories(grblhal_sim_lib
        PUBLIC  ${GRBLHAL_SIM_DIR}
        PRIVATE ${GRBLHAL_DIR}
    )
    target_link_libraries(grblhal_sim_lib PRIVATE grbl sdcard PUBLIC m rt pthread)
    target_compile_definitions(grblhal_sim_lib PRIVATE F_CPU=16000000 PLATFORM_LINUX)
    target_compile_options(grblhal_sim_lib PRIVATE -fno-strict-aliasing)

    # There is ONE firmware instance and SimulatorEngine arbitrates who owns
    # it, so the two tests that run it for real share a ctest RESOURCE_LOCK
    # below: started concurrently, the second one waits for an instance the
    # first never hands back. The lock is kept as a second line of defence;
    # the first is that neither test is configured at all by default.
    set(SIMULATOR_SOURCES
        ${HAZOR_ROOT}/src/machine/simulator/OfflineSimulator.cpp
        ${HAZOR_ROOT}/src/machine/simulator/SimulatorEngine.cpp
        ${HAZOR_ROOT}/src/machine/simulator/SimProvisioning.cpp
        ${HAZOR_ROOT}/src/machine/simulator/SimDiagnostics.cpp
        ${HAZOR_ROOT}/src/machine/simulator/MotionTrace.cpp
        ${HAZOR_ROOT}/src/machine/profile/VirtualMachine.cpp
        ${HAZOR_ROOT}/src/machine/profile/MachineView.cpp
    )

    # Runs the firmware for real: the only place the Preview's two
    # load-bearing claims can be checked -- that the timing is the planner's
    # (acceleration included) and that calculating it costs far less than
    # the job would take.
    # GrblCompiler + RasterScan are in here so one case can feed the firmware
    # the G-code the PRODUCT emits for an image (the compact G91 raster
    # stream, P1.1) rather than hand-written lines: the controller is the
    # only independent judge of whether those deltas resolve to the
    # toolpath's own geometry.
    hazor_test(offline-simulation
        SOURCES ${SIMULATOR_SOURCES}
                ${HAZOR_ROOT}/src/machine/simulation/SimulationTimeline.cpp
                ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCompiler.cpp
                ${HAZOR_ROOT}/src/cam/raster/RasterScan.cpp
        LIBS Qt6::Gui grblhal_sim_lib
        LOCK grblhal-firmware)

    # The safety layer's DIFFERENTIAL oracle: the same G-code read by
    # GrblCommandInterpreter and executed by the real firmware, with the two
    # accounts of position, feed, beam and -- the reason it is worth the
    # firmware -- the box an arc sweeps compared. Skipped along with
    # unit-offline-simulation when 3rdparty/grblhal has not been fetched,
    # since the oracle IS the firmware.
    hazor_test(safety-oracle
        SOURCES ${SIMULATOR_SOURCES}
                ${HAZOR_ROOT}/src/controller/backends/grbl/GrblCommandInterpreter.cpp
        LIBS Qt6::Gui grblhal_sim_lib
        LOCK grblhal-firmware)

    # One label for the pair, so they can be run (or excluded) as a group:
    #   ctest -L grblhal -j1        /   ctest -LE grblhal
    set_tests_properties(unit-offline-simulation unit-safety-oracle
        PROPERTIES LABELS grblhal)
elseif(NOT HAZOR_TESTS_GRBLHAL)
    message(STATUS
        "HAZOR_TESTS_GRBLHAL is OFF -- unit-offline-simulation and "
        "unit-safety-oracle are not built. "
        "Configure with TESTS_GRBLHAL=ON ./scripts/tests.sh to run them.")
else()
    message(STATUS
        "3rdparty/grblhal is missing -- skipping unit-offline-simulation and "
        "unit-safety-oracle. "
        "Run ./scripts/build/fetch-grblhal.sh to enable them.")
endif()
