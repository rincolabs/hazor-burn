cmake_minimum_required(VERSION 3.16)
project(HazorBurn VERSION 0.0.2 LANGUAGES C CXX)

# Pre-release label for the version above: "beta", "rc1", … or empty for a
# final release. project(... VERSION ...) accepts digits only, so the label
# lives here next to it and this is the one place to set it. Both the generated
# header and the packaging scripts read these two lines, so the splash screen,
# the About diagnostics, the MCP server info and the package file name always
# agree: 0.0.2 with an empty label, 0.0.2-beta with "beta".
set(HAZOR_VERSION_SUFFIX "beta")
set(HAZOR_VERSION_FULL "${PROJECT_VERSION}")
if(HAZOR_VERSION_SUFFIX)
    set(HAZOR_VERSION_FULL "${PROJECT_VERSION}-${HAZOR_VERSION_SUFFIX}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

option(HAZOR_STRICT_DEPENDENCIES
    "Reject Qt/OpenCV/zlib libraries outside HAZOR_DEPENDENCY_ROOT" OFF)
option(HAZOR_DEVELOPMENT_PATHS
    "Embed the source checkout as a development-only resource fallback" ON)
set(HAZOR_DEPENDENCY_ROOT "" CACHE PATH
    "Target-specific 3rdparty prefix accepted by strict dependency checks")

if(HAZOR_STRICT_DEPENDENCIES AND NOT HAZOR_DEPENDENCY_ROOT)
    message(FATAL_ERROR
        "HAZOR_STRICT_DEPENDENCIES=ON requires HAZOR_DEPENDENCY_ROOT. "
        "Use scripts/build.sh --target <target> after preparing dependencies.")
endif()

set(_HAZOR_FIND_ONLY_PATH)
if(HAZOR_STRICT_DEPENDENCIES)
    list(APPEND _HAZOR_FIND_ONLY_PATH NO_DEFAULT_PATH)
endif()

if(MSVC)
    # /utf-8: source/exec charset. /bigobj: large TUs (CanvasView.cpp, MainWindow.cpp)
    # exceed the COFF section limit otherwise (fatal error C1128).
    add_compile_options(/utf-8 /bigobj)
    # MSVC's <cmath> only exposes M_PI & friends when this is defined before the
    # header is parsed; several files use M_PI via plain <cmath> (glibc has it by
    # default, MSVC does not).
    add_compile_definitions(_USE_MATH_DEFINES)
endif()

option(USE_RHI "Use QRhi rendering backend (Vulkan/Metal/D3D12)" OFF)

if(USE_RHI)
    find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGLWidgets Network Concurrent Rhi SerialPort)
    find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
    add_compile_definitions(ORION_USE_RHI)
else()
    find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGLWidgets Network Concurrent SerialPort)
endif()

find_package(OpenCV REQUIRED COMPONENTS core imgproc imgcodecs)

# zlib: brush import inflates compressed PNG text chunks (.kpp) and DEFLATE'd
# ZIP entries (.bundle). Available everywhere OpenCV/Qt already pull it in.
find_package(ZLIB REQUIRED)

# RmlUi (MIT, see docs/BUILD.md "RmlUi screens"): the markup/CSS engine
# behind src/ui/rmlui/ and the machine screens. A prebuilt static RmlCore, in the same
# per-target prebuilt-cache layout as Qt/OpenCV/zlib above -- unlike
# clipper2_lib/lexbor_lib below, its own build is not CMake-subproject-simple
# (precompiled headers, its own dependency resolution), so it is prepared
# once outside this build the same way Qt/OpenCV/zlib are.
set(RMLUI_PREFIX "" CACHE PATH "RmlUi prebuilt prefix (lib/librmlui.a + include/RmlUi)")
find_path(RMLUI_INCLUDE_DIR "RmlUi/Core.h" PATHS "${RMLUI_PREFIX}/include" ${_HAZOR_FIND_ONLY_PATH})
find_library(RMLUI_LIBRARY NAMES rmlui PATHS "${RMLUI_PREFIX}/lib" ${_HAZOR_FIND_ONLY_PATH})
if(NOT RMLUI_INCLUDE_DIR OR NOT RMLUI_LIBRARY)
    message(FATAL_ERROR
        "RmlUi not found under RMLUI_PREFIX='${RMLUI_PREFIX}'. See docs/BUILD.md "
        "\"RmlUi integration test\" for how to build it.")
endif()
# RmlCore's default font engine links Freetype PRIVATEly; since it is
# consumed here as a raw prebuilt archive rather than through RmlUi's own
# exported CMake config, that dependency is not propagated automatically and
# has to be linked again explicitly.
find_package(Freetype REQUIRED)
# On targets where Freetype itself is a static archive without its own CMake
# package (e.g. Qt's bundled Freetype on Windows, see scripts/build.sh), that
# archive's own static dependencies -- PNG, for its embedded-bitmap loader --
# do not come along automatically and must be named explicitly.
set(FREETYPE_EXTRA_LIBRARIES "" CACHE STRING
    "Extra static libraries Freetype's own archive depends on for this target")
add_library(rmlui_prebuilt STATIC IMPORTED)
set_target_properties(rmlui_prebuilt PROPERTIES
    IMPORTED_LOCATION "${RMLUI_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${RMLUI_INCLUDE_DIR}")
target_link_libraries(rmlui_prebuilt INTERFACE Freetype::Freetype ${FREETYPE_EXTRA_LIBRARIES})
# The prebuilt archive was built with BUILD_SHARED_LIBS=OFF, so its own symbols
# are plain (not __declspec(dllexport)). Consumed without RmlUi's own CMake
# package config (see above), callers never pick up its RMLUI_STATIC_LIB
# compile definition either, so Core/Header.h assumes a DLL import on Windows
# and the linker looks for nonexistent __imp_* stubs.
target_compile_definitions(rmlui_prebuilt INTERFACE RMLUI_STATIC_LIB)

function(_hazor_require_dependency_path label path)
    if(NOT path)
        message(FATAL_ERROR "Strict dependency check: ${label} did not report a path")
    endif()
    get_filename_component(_hazor_dep_root "${HAZOR_DEPENDENCY_ROOT}" ABSOLUTE)
    get_filename_component(_hazor_dep_path "${path}" ABSOLUTE)
    file(TO_CMAKE_PATH "${_hazor_dep_root}/" _hazor_dep_root)
    file(TO_CMAKE_PATH "${_hazor_dep_path}/" _hazor_dep_path)
    string(FIND "${_hazor_dep_path}" "${_hazor_dep_root}" _hazor_dep_prefix)
    if(NOT _hazor_dep_prefix EQUAL 0)
        message(FATAL_ERROR
            "Strict dependency check: ${label} resolved outside the target prefix.\n"
            "  resolved: ${path}\n"
            "  allowed:  ${HAZOR_DEPENDENCY_ROOT}\n"
            "Prepare the dependency for this target instead of using a host fallback.")
    endif()
    message(STATUS "${label}: ${path}")
endfunction()

if(HAZOR_STRICT_DEPENDENCIES)
    _hazor_require_dependency_path("Qt 6 package" "${Qt6_DIR}")
    _hazor_require_dependency_path("OpenCV package" "${OpenCV_DIR}")
    _hazor_require_dependency_path("zlib headers" "${ZLIB_INCLUDE_DIRS}")
    if(ZLIB_LIBRARY)
        _hazor_require_dependency_path("zlib library" "${ZLIB_LIBRARY}")
    elseif(ZLIB_LIBRARY_RELEASE)
        _hazor_require_dependency_path("zlib library" "${ZLIB_LIBRARY_RELEASE}")
    else()
        message(FATAL_ERROR "Strict dependency check: zlib did not report a library path")
    endif()
endif()

# PDFium (BSD-3-Clause): reading vector geometry out of .pdf and .ai, behind
# io/import/PdfVectorImportAdapter. Prebuilt, because upstream only builds
# through GN/depot_tools -- provisioned by scripts/build/fetch-pdfium.sh into
# the same per-target cache as Qt/OpenCV/zlib.
#
# It is deliberately NOT linked. The adapter resolves the entry points it uses
# through QLibrary at runtime (io/import/PdfiumLibrary.cpp), which buys two
# things worth more than the simpler call syntax:
#
#   * Nothing enters the link line, which is what makes the MinGW cross build
#     free. The public API is C, so there is no C++ ABI to disagree about, but
#     the shipped header declares every function __declspec(dllimport) on
#     Windows -- so merely taking the address of one would demand an import
#     library that the GNU linker cannot read from the MSVC .lib in the
#     package (see generate_mingw_import_library() in scripts/build/common.sh
#     for what linking it instead would cost).
#   * A missing library degrades to "PDF is not in the import filter" rather
#     than an executable the loader refuses to start -- which is what an 8 MB
#     optional dependency should cost when it is absent.
#
# So only the headers are consumed here, and they must come from the SAME
# release as the binary: PdfiumLibrary.cpp static_asserts every resolved
# signature against this header, so a mismatched pair fails to compile instead
# of calling through a wrong prototype at runtime.
set(PDFIUM_PREFIX "" CACHE PATH
    "PDFium prebuilt prefix (include/fpdfview.h + the runtime library)")
find_path(PDFIUM_INCLUDE_DIR "fpdfview.h" PATHS "${PDFIUM_PREFIX}/include"
    ${_HAZOR_FIND_ONLY_PATH})
if(PDFIUM_INCLUDE_DIR)
    set(HAZOR_WITH_PDFIUM ON)
    if(HAZOR_STRICT_DEPENDENCIES)
        _hazor_require_dependency_path("PDFium headers" "${PDFIUM_INCLUDE_DIR}")
    else()
        message(STATUS "PDFium headers: ${PDFIUM_INCLUDE_DIR}")
    endif()
else()
    set(HAZOR_WITH_PDFIUM OFF)
    message(STATUS
        "PDFium headers not found under PDFIUM_PREFIX='${PDFIUM_PREFIX}' -- "
        "PDF/AI import is compiled out of this build. "
        "Run ./scripts/build/fetch-pdfium.sh to provision it.")
endif()

# Single source of truth for the app version: project(... VERSION ...) and
# HAZOR_VERSION_SUFFIX above. Everything that displays a version (splash screen,
# About dialog, MCP server info, packaging) derives from the generated header
# instead of a hardcoded literal.
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core/Version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/core/Version.hpp
    @ONLY)

add_executable(Hazor WIN32 MACOSX_BUNDLE
    src/main.cpp

    src/core/Tile.hpp
    src/core/TileManager.cpp
    src/core/TileManager.hpp
    src/core/DirtyRegion.cpp
    src/core/DirtyRegion.hpp
    src/core/ViewportCamera.cpp
    src/core/ViewportCamera.hpp
    src/core/RenderScheduler.cpp
    src/core/RenderScheduler.hpp
    src/core/RasterLayerStorage.cpp
    src/core/RasterLayerStorage.hpp
    src/core/Layer.hpp
    src/core/Layer.cpp
    src/core/AdjustmentTypes.hpp
    src/core/AdjustmentTypes.cpp
    src/core/CurvesData.hpp
    src/core/CurvesData.cpp
    src/core/ColorBalanceData.hpp
    src/core/ColorBalanceData.cpp
    src/core/HueSaturationData.hpp
    src/core/HueSaturationData.cpp
    src/core/RasterProcessData.hpp
    src/core/RasterProcessData.cpp
    src/core/ColorEngine.cpp
    src/core/ColorEngine.hpp
    src/core/SwatchManager.cpp
    src/core/SwatchManager.hpp
    src/core/AppPaths.cpp
    src/core/AppPaths.hpp
    src/core/CrashHandler.cpp
    src/core/CrashHandler.hpp
    src/core/Document.hpp
    src/core/Document.cpp
    src/core/GuideTypes.cpp
    src/core/GuideTypes.hpp
    src/core/GuideManager.cpp
    src/core/GuideManager.hpp
    src/core/GridTypes.cpp
    src/core/GridTypes.hpp
    src/core/PerformanceConfig.hpp
    src/core/ShapeTypes.hpp
    src/core/Clipboard.cpp
    src/core/CanvasDisplayMode.hpp
    src/core/ObjectOperationIndex.hpp
    src/core/Clipboard.hpp
    src/core/SelectionMask.cpp
    src/core/SelectionMask.hpp
    src/core/BoxSelection.cpp
    src/core/BoxSelection.hpp
    src/core/LayerEffect.cpp
    src/core/LayerEffect.hpp

    src/gradient/GradientTypes.cpp
    src/gradient/GradientTypes.hpp
    src/gradient/GradientRenderer.cpp
    src/gradient/GradientRenderer.hpp
    src/gradient/GradientPresetManager.cpp
    src/gradient/GradientPresetManager.hpp
    src/gradient/GradientCommand.cpp
    src/gradient/GradientCommand.hpp

    # Preset library (feat-preset-manager.md): machine models, materials,
    # operation/flow presets, positions and macros. Depends on ops_lib
    # (Operation/OperationParams), machine/profile (MachineId/MachineProfile)
    # and the OperationParamsIO above; not a separate static lib for the same
    # reason OperationParamsIO is not one -- it is this high in the
    # dependency graph already.
    src/presets/PresetTypes.hpp
    src/presets/BuiltinPresetCatalog.cpp
    src/presets/BuiltinPresetCatalog.hpp
    src/presets/BuiltinPresetData.cpp
    src/presets/BuiltinPresetData.hpp
    src/presets/MachineModelStore.cpp
    src/presets/MachineModelStore.hpp
    src/presets/MaterialStore.cpp
    src/presets/MaterialStore.hpp
    src/presets/PresetStore.cpp
    src/presets/PresetStore.hpp
    src/presets/RuntimePresetGenerator.cpp
    src/presets/RuntimePresetGenerator.hpp
    src/presets/RuntimePresetService.cpp
    src/presets/RuntimePresetService.hpp

    src/engine/ImageEngine.cpp
    src/engine/ImageEngine.hpp
    src/engine/ColorSamplerService.cpp
    src/engine/ColorSamplerService.hpp
    src/engine/ShapeRenderer.cpp
    src/engine/ShapeRenderer.hpp
    src/engine/ShapeVectorRenderer.cpp
    src/engine/ShapeVectorRenderer.hpp

    src/controller/ImageController.cpp
    src/controller/ImageController_Tools.cpp
    src/controller/ImageController_SmartObjects.cpp
    src/controller/ImageController_Operations.cpp
    src/controller/ImageController_Vector.cpp
    src/controller/ImageController_Helpers.cpp
    src/controller/StructuralEdit.hpp
    src/controller/ImageController.hpp
    src/controller/CommandHistory.cpp
    src/controller/CommandHistory.hpp

    src/tools/ToolCall.hpp
    src/shape/ShapePresetFactory.cpp
    src/shape/ShapePresetFactory.hpp
    src/shape/ShapeLayerUpdater.cpp
    src/shape/ShapeLayerUpdater.hpp
    src/shape/ShapeIconLibrary.cpp
    src/shape/ShapeIconLibrary.hpp
    src/shape/SvgCssStyleSheet.cpp
    src/shape/SvgCssStyleSheet.hpp
    src/shape/SvgShapeConverter.cpp
    src/shape/SvgShapeConverter.hpp
    src/shape/ShapeCommands.hpp
    src/shape/PathEditor.cpp
    src/shape/PathEditor.hpp
    src/shape/PathOps.cpp
    src/shape/PathOps.hpp
    src/shape/CurveFit.cpp
    src/shape/CurveFit.hpp
    src/shape/PathDedup.cpp
    src/shape/PathDedup.hpp
    src/trace/ImageTracer.cpp
    src/trace/ImageTracer.hpp
    src/trace/TraceParams.hpp
    src/shape/CamShapeStyle.hpp
    src/shape/CompoundFill.hpp
    src/shape/VectorPathPainter.hpp
    src/transform/TransformTypes.hpp
    src/transform/NodePlacement.cpp
    src/transform/NodePlacement.hpp
    src/transform/NodeReparent.cpp
    src/transform/NodeReparent.hpp
    src/transform/HandleGlyphs.cpp
    src/transform/HandleGlyphs.hpp
    src/transform/ObjectBounds.cpp
    src/transform/ObjectBounds.hpp
    src/transform/ObjectArray.cpp
    src/transform/ObjectArray.hpp
    src/transform/TestGrid.cpp
    src/transform/TestGrid.hpp
    src/transform/MeasureProbe.cpp
    src/transform/MeasureProbe.hpp
    src/transform/SnapEngine.cpp
    src/transform/SnapEngine.hpp
    src/transform/SnapTargets.cpp
    src/transform/SnapTargets.hpp
    src/transform/TransformController.cpp
    src/transform/TransformController.hpp
    src/tools/ToolCatalog.cpp
    src/tools/ToolCatalog.hpp
    src/tools/ToolExecutor.cpp
    src/tools/ToolExecutor.hpp

    src/agent/AgentConfig.hpp
    src/agent/AgentPresetManager.cpp
    src/agent/AgentPresetManager.hpp
    src/agent/LLMClient.cpp
    src/agent/LLMClient.hpp
    src/agent/AgentController.cpp
    src/agent/AgentController.hpp

    src/ai/InpaintTypes.hpp
    src/ai/ImageGenProvider.hpp
    src/ai/ImageGenProviderFactory.cpp
    src/ai/ImageGenProviderFactory.hpp
    src/ai/A1111ImageGenProvider.cpp
    src/ai/A1111ImageGenProvider.hpp
    src/ai/OpenAIImageGenProvider.cpp
    src/ai/OpenAIImageGenProvider.hpp
    src/ai/StabilityImageGenProvider.cpp
    src/ai/StabilityImageGenProvider.hpp
    src/ai/GeminiImageGenProvider.cpp
    src/ai/GeminiImageGenProvider.hpp
    src/ai/AggregatorImageGenProvider.cpp
    src/ai/AggregatorImageGenProvider.hpp
    src/ai/PromptAssistProvider.cpp
    src/ai/PromptAssistProvider.hpp

    src/mcp/McpServer.cpp
    src/mcp/McpServer.hpp
    src/mcp/McpProtocol.cpp
    src/mcp/McpProtocol.hpp
    src/mcp/McpSettings.hpp
    src/mcp/HttpParser.cpp
    src/mcp/HttpParser.hpp
    src/mcp/McpTypes.hpp

    src/color/AdvancedIccColorEngine.hpp
    src/color/ColorEngine.hpp
    src/color/ColorManagementService.cpp
    src/color/ColorManagementService.hpp
    src/color/ColorManagementSettings.hpp
    src/color/ColorProfile.cpp
    src/color/ColorProfile.hpp
    src/color/ColorProfileRepository.cpp
    src/color/ColorProfileRepository.hpp
    src/color/DisplayProfileService.cpp
    src/color/DisplayProfileService.hpp
    src/color/QtColorEngine.cpp
    src/color/QtColorEngine.hpp
    src/color/SoftProofSettings.hpp

    src/io/ImageIO.cpp
    src/io/SvgDocumentIO.cpp
    src/io/SvgDocumentIO.hpp
    src/io/ImageIO.hpp
    src/io/ImageCodec.cpp
    src/io/ImageCodec.hpp
    src/io/VectorImportTypes.hpp
    src/io/IVectorImportAdapter.hpp
    src/io/VectorImportManager.cpp
    src/io/VectorImportManager.hpp
    src/io/import/SvgVectorImportAdapter.cpp
    src/io/import/SvgVectorImportAdapter.hpp
    src/io/import/DxfVectorImportAdapter.cpp
    src/io/import/DxfVectorImportAdapter.hpp
    # Not in ops_lib below: it needs core::rasterprocess::algorithmId(), and
    # core/ already depends on ops_lib (RasterProcessData.hpp includes
    # OperationParams.hpp) -- linking the other way would be a cycle. Shared
    # with ProjectFileService.cpp's "operations" key so there is one
    # OperationType/OperationParams <-> JSON formula, not two.
    src/operations/OperationParamsIO.cpp
    src/operations/OperationParamsIO.hpp
    src/io/ProjectFileService.cpp
    src/io/ProjectFileService.hpp
    src/io/RecentFilesManager.cpp
    src/io/RecentFilesManager.hpp
    # ── Smart Objects (tmp/feat-smartobjects.md) ──
    # A Smart Object instance is an ordinary Type::Layer whose Layer carries a
    # SmartObjectData payload; nothing here touches the compositors.
    src/smartobject/SmartObjectData.hpp
    src/smartobject/DocumentContainer.hpp
    src/smartobject/DocumentContainer.cpp
    src/smartobject/ContainerRegistry.hpp
    src/smartobject/ContainerRegistry.cpp
    src/smartobject/SmartObjectRenderService.hpp
    src/smartobject/SmartObjectRenderService.cpp
    src/smartobject/SmartObjectCommands.hpp
    src/smartobject/SmartObjectTransfer.hpp
    src/smartobject/SmartObjectTransfer.cpp



    src/text/TextTypes.hpp
    src/text/TextLayoutEngine.cpp
    src/text/TextLayoutEngine.hpp
    src/text/TextRenderer.cpp
    src/text/TextRenderer.hpp
    src/text/TextEditorController.cpp
    src/text/TextEditorController.hpp
    src/text/TextVectorizer.cpp
    src/text/TextVectorizer.hpp
    src/text/TextGeometry.cpp
    src/text/TextGeometry.hpp

    src/renderer/RenderBackend.hpp
    src/renderer/OpenGLBackend.hpp
    src/renderer/RenderParams.hpp
    src/renderer/RenderContext.hpp
    src/renderer/CamRasterBake.hpp
    src/renderer/CamRasterBake.cpp
    src/renderer/CamStyleResolver.hpp
    src/renderer/DocumentCompositor.hpp
    src/renderer/DocumentCompositor.cpp
    src/renderer/BlendRules.hpp
    src/renderer/BlendMath.hpp
    src/renderer/BlendShaderLib.hpp
    src/renderer/SamplingShaderLib.hpp
    src/renderer/ProjectionCache.hpp
    src/renderer/ProjectionCache.cpp
    src/renderer/AsyncProjectionBuilder.hpp
    src/renderer/AsyncProjectionBuilder.cpp
    src/renderer/AsyncStyleBaker.hpp
    src/renderer/AsyncStyleBaker.cpp
    src/renderer/StyleBakePool.hpp
    src/renderer/StyleBakePool.cpp
    src/renderer/GPUViewport.cpp
    src/renderer/GPUViewport_Shaders.cpp
    src/renderer/GPUViewport_Overlays.cpp
    src/renderer/GPUViewport_Crop.cpp
    src/renderer/GPUViewport.hpp
    src/renderer/LayerCompositor.cpp
    src/renderer/LayerCompositor.hpp
    src/renderer/ScreenStore.cpp
    src/renderer/ScreenStore.hpp
    src/renderer/VectorPassDebug.hpp
    src/renderer/VectorRasterPass.cpp
    src/renderer/VectorRasterPass.hpp
    src/renderer/MeasureOverlay.cpp
    src/renderer/MeasureOverlay.hpp
    src/renderer/GoToPositionOverlay.cpp
    src/renderer/GoToPositionOverlay.hpp
    src/renderer/RulerGuideOverlay.cpp
    src/renderer/RulerGuideOverlay.hpp
    src/renderer/TileRenderer.cpp
    src/renderer/TileRenderer.hpp
    src/renderer/MipmapCache.cpp
    src/renderer/MipmapCache.hpp
    src/renderer/CanvasView.cpp
    src/renderer/CanvasView.hpp

    src/cache/RenderCache.cpp
    src/cache/RenderCache.hpp

    src/async/AsyncJob.hpp
    src/async/AsyncJobSystem.cpp
    src/async/AsyncJobSystem.hpp

    src/processing/FilterProcessor.cpp
    src/processing/FilterProcessor.hpp
    src/processing/PreviewRenderer.cpp
    src/processing/PreviewRenderer.hpp

    src/memory/BufferPool.cpp
    src/memory/BufferPool.hpp

    src/resources/resources.qrc

    # RmlUi screens (see docs/BUILD.md "RmlUi screens"): the shared host
    # (runtime/view/dialog).
    src/ui/rmlui/RmlUiDialog.cpp
    src/ui/rmlui/RmlUiDialog.hpp
    src/ui/rmlui/RmlUiElements.cpp
    src/ui/rmlui/RmlUiElements.hpp
    src/ui/rmlui/RmlUiMarkup.cpp
    src/ui/rmlui/RmlUiMarkup.hpp
    src/ui/rmlui/RmlUiRuntime.cpp
    src/ui/rmlui/RmlUiRuntime.hpp
    src/ui/rmlui/RmlUiScreen.cpp
    src/ui/rmlui/RmlUiScreen.hpp
    src/ui/rmlui/RmlUiTheme.cpp
    src/ui/rmlui/RmlUiTheme.hpp
    src/ui/rmlui/RmlUiView.cpp
    src/ui/rmlui/RmlUiView.hpp

    src/ui/LayerPanel.cpp
    src/ui/LayerItemDelegate.cpp
    src/ui/LayerItemDelegate.hpp
    src/ui/LayerStylesDialog.cpp
    src/ui/LayerStylesDialog.hpp
    src/ui/ColorPanel.cpp
    src/ui/ColorPanel.hpp
    src/ui/SwatchesPanel.cpp
    src/ui/SwatchesPanel.hpp
    src/ui/AppComboBox.cpp
    src/ui/AppComboBox.hpp
    src/ui/AppDialogChrome.hpp
    src/ui/AppDialogChrome.cpp
    src/ui/AppMessageDialog.hpp
    src/ui/AppMessageDialog.cpp
    src/ui/ColorMixerPanel.cpp
    src/ui/ColorMixerPanel.hpp
    src/ui/ColorPaletteBar.cpp
    src/ui/ColorPaletteBar.hpp
    src/ui/ZoomComboBox.cpp
    src/ui/ZoomComboBox.hpp
    src/ui/ColorSwapWidget.cpp
    src/ui/ColorSwapWidget.hpp
    src/ui/colorpicker/ColorPickerDialog.cpp
    src/ui/colorpicker/ColorPickerDialog.hpp
    src/ui/colorpicker/CanvasColorPickSource.cpp
    src/ui/colorpicker/CanvasColorPickSource.hpp
    src/ui/colorpicker/SaturationBrightnessArea.cpp
    src/ui/colorpicker/SaturationBrightnessArea.hpp
    src/ui/colorpicker/ColorHueSlider.cpp
    src/ui/colorpicker/ColorHueSlider.hpp
    src/ui/colorpicker/ColorPreviewWidget.cpp
    src/ui/colorpicker/ColorPreviewWidget.hpp
    src/ui/colorpicker/ColorFieldsWidget.cpp
    src/ui/colorpicker/ColorFieldsWidget.hpp
    src/ui/color/AssignProfileDialog.cpp
    src/ui/color/AssignProfileDialog.hpp
    src/ui/color/ConvertToProfileDialog.cpp
    src/ui/color/ConvertToProfileDialog.hpp
    src/ui/color/MissingProfileDialog.cpp
    src/ui/color/MissingProfileDialog.hpp
    src/ui/color/ProfileMismatchDialog.cpp
    src/ui/color/ProfileMismatchDialog.hpp
    src/ui/color/SoftProofDialog.cpp
    src/ui/color/SoftProofDialog.hpp
    src/ui/DropdownSlider.cpp
    src/ui/DropdownSlider.hpp
    src/ui/ColorTrack.cpp
    src/ui/ColorTrack.hpp
    src/ui/GradientSlider.cpp
    src/ui/GradientSlider.hpp
    src/ui/ScrubbableValueInput.cpp
    src/ui/ScrubbableValueInput.h
    src/ui/ProgressDialog.cpp
    src/ui/ProgressDialog.h
    src/ui/AgentConfigWidget.cpp
    src/ui/AgentConfigWidget.hpp
    src/ui/GenerativeFillDialog.cpp
    src/ui/GenerativeFillDialog.hpp
    src/ui/AppDiagnostics.hpp
    src/ui/AppDiagnostics.cpp
    src/ui/AboutDialog.hpp
    src/ui/AboutDialog.cpp
    src/ui/AppSettingsDialog.cpp
    src/ui/AppSettingsDialog.hpp
    src/ui/ColorSettingsPage.cpp
    src/ui/ColorSettingsPage.hpp
    src/ui/GeneralSettingsPage.cpp
    src/ui/GeneralSettingsPage.hpp
    src/ui/McpSettingsPage.cpp
    src/ui/McpSettingsPage.hpp
    src/ui/OptimizationSettings.hpp
    src/ui/OptimizationSettingsPage.cpp
    src/ui/OptimizationSettingsPage.hpp
    src/ui/RulerGuideSettingsPage.cpp
    src/ui/RulerGuideSettingsPage.hpp
    src/ui/MainWindow.cpp
    src/ui/MainWindow_Menus.cpp
    src/ui/MainWindow_Workspaces.cpp
    src/ui/MainWindow.hpp
    src/ui/WorkspaceManager.cpp
    src/ui/WorkspaceManager.hpp
    src/ui/ShortcutManager.cpp
    src/ui/ShortcutManager.hpp
    src/ui/ShortcutSettingsPage.cpp
    src/ui/ShortcutSettingsPage.hpp
    src/ui/CheckableRow.cpp
    src/ui/CheckableRow.hpp
    src/ui/CustomShapesPanel.cpp
    src/ui/CustomShapesPanel.hpp
    src/ui/gradient/GradientPreviewWidget.cpp
    src/ui/gradient/GradientPreviewWidget.hpp
    src/ui/gradient/GradientStopEditor.cpp
    src/ui/gradient/GradientStopEditor.hpp
    src/ui/gradient/GradientEditorDialog.cpp
    src/ui/gradient/GradientEditorDialog.hpp
    src/ui/NewDocumentDialog.cpp
    src/ui/NewDocumentDialog.hpp
    src/ui/RefineEdgeDialog.cpp
    src/ui/RefineEdgeDialog.hpp
    src/ui/TitleBar.cpp
    src/ui/TitleBar.hpp
    src/ui/FramelessResizer.cpp
    src/ui/FramelessResizer.hpp
    src/ui/SplashScreen.cpp
    src/ui/SplashScreen.hpp
    src/ui/TransformFieldsWidget.cpp
    src/ui/TransformFieldsWidget.hpp
    src/ui/PropertiesPanel.cpp
    src/ui/PropertiesPanel.hpp
    src/ui/CurvesEditorWidget.cpp
    src/ui/CurvesEditorWidget.hpp
    src/ui/AdjustmentPanelBar.cpp
    src/ui/AdjustmentPanelBar.hpp
    src/ui/ColorBalanceAdjustmentWidget.cpp
    src/ui/ColorBalanceAdjustmentWidget.hpp
    src/ui/HueSaturationAdjustmentWidget.cpp
    src/ui/HueSaturationAdjustmentWidget.hpp
    src/ui/ToneAdjustmentWidget.cpp
    src/ui/ToneAdjustmentWidget.hpp
    src/ui/image/AdjustmentParamSpec.cpp
    src/ui/image/AdjustmentParamSpec.hpp
    src/ui/image/ImageAdjustSlider.cpp
    src/ui/image/ImageAdjustSlider.hpp
    src/ui/image/ImageEditDialog.cpp
    src/ui/image/ImageEditDialog.hpp
    src/ui/image/ImageTraceDialog.cpp
    src/ui/image/ImageTraceDialog.hpp
    src/ui/image/ImageNodeSection.cpp
    src/ui/image/ImageNodeSection.hpp
    src/ui/image/ImagePreviewView.cpp
    src/ui/image/ImagePreviewView.hpp
    src/ui/image/PreviewTileResampler.cpp
    src/ui/image/PreviewTileResampler.hpp
    src/ui/HistogramPanel.cpp
    src/ui/HistogramPanel.hpp
    src/ui/HistogramWidget.cpp
    src/ui/HistogramWidget.hpp
    src/ui/HistogramStatsWidget.cpp
    src/ui/HistogramStatsWidget.hpp
    src/histogram/HistogramGenerator.cpp
    src/histogram/HistogramGenerator.hpp
    src/histogram/HistogramCacheManager.cpp
    src/histogram/HistogramCacheManager.hpp
    src/histogram/HistogramRenderer.cpp
    src/histogram/HistogramRenderer.hpp
    src/histogram/HistogramTypes.hpp
    src/ui/HistoryPanel.cpp
    src/ui/HistoryPanel.hpp
    src/ui/OperationCard.cpp
    src/ui/OperationCard.hpp
    src/ui/OperationSettingsDialog.cpp
    src/ui/OperationSettingsDialog.hpp
    src/ui/OperationFlowPanel.cpp
    src/ui/OperationFlowPanel.hpp
    src/ui/BottomPanelBar.cpp
    src/ui/BottomPanelBar.hpp
    src/ui/HelpersPanel.cpp
    src/ui/HelpersPanel.hpp
    src/ui/ConsolePanel.cpp
    src/ui/ConsolePanel.hpp
    src/ui/OperationColorCheckBox.cpp
    src/ui/OperationColorCheckBox.hpp
    src/ui/OperationRouteIcon.cpp
    src/ui/OperationRouteIcon.hpp
    src/ui/QuickOperationsPanel.cpp
    src/ui/QuickOperationsPanel.hpp
    src/ui/ToggleSwitch.cpp
    src/ui/ToggleSwitch.hpp
    src/ui/MachinePanel.cpp
    src/ui/MachinePanel.hpp
    src/ui/MachineBottomPanel.cpp
    src/ui/MachineBottomPanel.hpp
    # Add Machine / Edit Machine / Manage Machines: RmlUi screens over the
    # shared panels (src/resources/rmlui/machine/), hosted by RmlUiDialog.
    src/ui/machine/rml/MachineFormModels.cpp
    src/ui/machine/rml/MachineFormModels.hpp
    src/ui/machine/rml/MachineFirmwareSettings.cpp
    src/ui/machine/rml/MachineFirmwareSettings.hpp
    src/ui/machine/rml/MachineWizardScreen.cpp
    src/ui/machine/rml/MachineWizardScreen.hpp
    src/ui/machine/rml/MachineEditScreen.cpp
    src/ui/machine/rml/MachineEditScreen.hpp
    src/ui/machine/rml/MachineCalibrationScreen.cpp
    src/ui/machine/rml/MachineCalibrationScreen.hpp
    src/ui/machine/rml/ManageMachinesScreen.cpp
    src/ui/machine/rml/ManageMachinesScreen.hpp
    src/ui/SafetyDisclaimerScreen.cpp
    src/ui/SafetyDisclaimerScreen.hpp
    # Preset Manager: an RmlUi screen (src/resources/rmlui/presets/) over the
    # preset library (src/presets/), hosted by RmlUiDialog in manage mode and
    # by PresetPicker in selection mode.
    src/ui/presets/PresetManagerScreen.cpp
    src/ui/presets/PresetManagerScreen.hpp
    src/ui/presets/PresetPicker.cpp
    src/ui/presets/PresetPicker.hpp
    src/ui/presets/PanelMaterial.cpp
    src/ui/presets/PanelMaterial.hpp
    src/ui/presets/MaterialDialog.cpp
    src/ui/presets/MaterialDialog.hpp
    # Burn workspace: an RmlUi screen (src/resources/rmlui/burn/) over the
    # same MachineController every machine panel drives, plus the native
    # MachineViewport it parks over the document's canvas placeholder.
    src/ui/machine/rml/BurnWorkspaceScreen.cpp
    src/ui/machine/rml/BurnWorkspaceScreen.hpp
    src/ui/machine/BurnWorkspaceDialog.cpp
    src/ui/machine/BurnWorkspaceDialog.hpp
    src/ui/JobProgressPanel.cpp
    src/ui/JobProgressPanel.hpp
    src/ui/viewport/MachineViewport.cpp
    src/ui/viewport/MachineViewport.hpp
    src/ui/viewport/MachineViewportTheme.cpp
    src/ui/viewport/MachineViewportTheme.hpp
    src/ui/preview/PreviewController.cpp
    src/ui/preview/PreviewController.hpp
    src/ui/preview/PreviewWindow.cpp
    src/ui/preview/PreviewWindow.hpp
    src/ui/machine/VirtualMachineWindow.cpp
    src/ui/machine/VirtualMachineWindow.hpp
    src/ui/machine/LiveMonitorWindow.cpp
    src/ui/machine/LiveMonitorWindow.hpp
    src/ui/AlignBar.cpp
    src/ui/AlignBar.hpp
    src/ui/FlowLayout.cpp
    src/ui/FlowLayout.hpp
    src/ui/HomeWorkspace.cpp
    src/ui/HomeWorkspace.hpp
    src/ui/RecentThumbnailCache.cpp
    src/ui/RecentThumbnailCache.hpp
    src/ui/ToolOptionsBar.cpp
    src/ui/ToolOptionsBar.hpp
    src/ui/PopupPanel.cpp
    src/ui/PopupPanel.hpp
    src/ui/ToolsPanel.cpp
    src/ui/ToolsPanel.hpp
    src/ui/ResizeLayerDialog.cpp
    src/ui/ResizeLayerDialog.hpp
    src/ui/ImageSizeDialog.cpp
    src/ui/ImageSizeDialog.hpp
    src/ui/CanvasSizeDialog.cpp
    src/ui/CanvasSizeDialog.hpp
    src/ui/OffsetShapesDialog.cpp
    src/ui/OffsetShapesDialog.hpp
    src/ui/ArrayDialog.cpp
    src/ui/ArrayDialog.hpp
    src/ui/TestGridDialog.cpp
    src/ui/TestGridDialog.hpp
    src/ui/dialogs/ToolDialog.cpp
    src/ui/dialogs/ToolDialog.hpp
    src/ui/dialogs/ParamRow.cpp
    src/ui/dialogs/ParamRow.hpp
    src/ui/dialogs/AdjustColorDialog.cpp
    src/ui/dialogs/AdjustColorDialog.hpp
    src/ui/dialogs/GaussianBlurDialog.cpp
    src/ui/dialogs/GaussianBlurDialog.hpp
    src/ui/dialogs/SharpenDialog.cpp
    src/ui/dialogs/SharpenDialog.hpp
    src/ui/dialogs/MedianBlurDialog.cpp
    src/ui/dialogs/MedianBlurDialog.hpp
    src/ui/dialogs/BoxBlurDialog.cpp
    src/ui/dialogs/BoxBlurDialog.hpp
    src/ui/dialogs/BilateralBlurDialog.cpp
    src/ui/dialogs/BilateralBlurDialog.hpp
    src/ui/dialogs/MotionBlurDialog.cpp
    src/ui/dialogs/MotionBlurDialog.hpp
    src/ui/dialogs/RadialBlurDialog.cpp
    src/ui/dialogs/RadialBlurDialog.hpp
    src/ui/dialogs/ZoomBlurDialog.cpp
    src/ui/dialogs/ZoomBlurDialog.hpp
    src/ui/dialogs/EdgeDetectDialog.cpp
    src/ui/dialogs/EdgeDetectDialog.hpp
    src/ui/dialogs/PosterizeDialog.cpp
    src/ui/dialogs/PosterizeDialog.hpp
    src/ui/dialogs/ThresholdDialog.cpp
    src/ui/dialogs/ThresholdDialog.hpp
    src/ui/dialogs/NoiseReduceDialog.cpp
    src/ui/dialogs/NoiseReduceDialog.hpp
    src/ui/dialogs/RemoveBgDialog.cpp
    src/ui/dialogs/RemoveBgDialog.hpp
)

file(GLOB_RECURSE IMAGE_EDITOR_SHAPE_SVG_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resources/shapes/*.svg"
)

qt_add_resources(Hazor "shape_icons"
    PREFIX "/shapes"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/src/resources/shapes"
    FILES ${IMAGE_EDITOR_SHAPE_SVG_FILES}
)

if(HAZOR_WITH_PDFIUM)
    target_sources(Hazor PRIVATE
        src/io/import/PdfiumLibrary.cpp
        src/io/import/PdfiumLibrary.hpp
        src/io/import/PdfVectorImportAdapter.cpp
        src/io/import/PdfVectorImportAdapter.hpp
    )
    # SYSTEM, because the vendor header is not ours to keep warning-clean.
    target_include_directories(Hazor SYSTEM PRIVATE "${PDFIUM_INCLUDE_DIR}")
    target_compile_definitions(Hazor PRIVATE HAZOR_WITH_PDFIUM)

    # The loader looks for the library next to the executable and nowhere a
    # machine's own installation could answer (PdfiumLibrary.cpp), so staging
    # it here is what makes a developer build able to open a PDF at all --
    # and it keeps that path identical to the one both packages ship.
    find_file(PDFIUM_RUNTIME_LIBRARY
        NAMES pdfium.dll libpdfium.so libpdfium.dylib
        PATHS "${PDFIUM_PREFIX}/bin" "${PDFIUM_PREFIX}/lib"
        ${_HAZOR_FIND_ONLY_PATH})
    if(PDFIUM_RUNTIME_LIBRARY)
        add_custom_command(TARGET Hazor POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${PDFIUM_RUNTIME_LIBRARY}" "$<TARGET_FILE_DIR:Hazor>"
            COMMENT "Staging PDFium beside the executable")
    else()
        message(STATUS
            "PDFium headers were found but its runtime library was not, under "
            "'${PDFIUM_PREFIX}' -- PDF/AI import will compile and then find "
            "nothing to load.")
    endif()
endif()

target_link_libraries(Hazor PRIVATE
    theme_lib
    geom_lib
    machine_lib
    ops_lib
    cam_lib
    transport_lib
    grbl_lib
    discovery_lib
    simulation_lib
    # shape/SvgCssStyleSheet.cpp -- the CSS cascade for SVG import. Listed
    # directly rather than inherited through one of the libs above because
    # the shape/ sources are compiled straight into this target.
    lexbor_lib
    # io/import/DxfVectorImportAdapter.cpp -- the DXF reader. Listed directly
    # for the same reason as lexbor_lib: the io/ sources are compiled straight
    # into this target.
    dxfrw_lib
    # trace/ImageTracer.cpp -- the bitmap tracer. Same reason again: the
    # trace/ sources are compiled straight into this target.
    potrace_lib
    rmlui_backend_lib
    Qt6::Widgets
    Qt6::OpenGLWidgets
    Qt6::Network
    Qt6::Concurrent
    ${OpenCV_LIBS}
    ZLIB::ZLIB
)

if(UNIX AND NOT APPLE)
    target_link_libraries(Hazor PRIVATE dl)
    target_link_options(Hazor PRIVATE -rdynamic)
endif()

if(WIN32)
    target_link_libraries(Hazor PRIVATE opengl32)
    # GUI subsystem (no console window) via add_executable(WIN32). Keep plain
    # main() instead of requiring a WinMain / Qt6::EntryPoint: /ENTRY:mainCRTStartup
    # uses the CRT entry that sets up argc/argv and calls main() under the
    # WINDOWS subsystem.
    if(MSVC)
        target_link_options(Hazor PRIVATE /ENTRY:mainCRTStartup)
    endif()
    # Embed the application icon into Hazor.exe (shows in Explorer, taskbar,
    # alt-tab). The .ico is pre-generated from app-icon.png by
    # tools/generate_app_icon_ico.py and versioned in the repo, so the build does
    # no conversion. MSVC's rc compiler handles .rc files added as sources.
    target_sources(Hazor PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/resources/app-icon.rc)
endif()

if(USE_RHI)
    target_link_libraries(Hazor PRIVATE Qt6::Rhi Qt6::GuiPrivate)
endif()

target_include_directories(Hazor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${OpenCV_INCLUDE_DIRS}
)

# AUTORCC runs the *host* rcc (QT_HOST_PATH), and rcc bakes a call to
# qResourceFeatureZstd() into the generated resource unit when the Qt it came
# from supports zstd. Whether that symbol exists is decided by the *target*
# Qt6Core, and Qt's win64_mingw package is built without zstd — so the Linux
# host tool's default emits a resource file the cross link cannot resolve.
if(NOT QT_FEATURE_zstd)
    set_property(TARGET Hazor APPEND PROPERTY AUTORCC_OPTIONS "--no-zstd")
endif()

set_target_properties(Hazor PROPERTIES
    OUTPUT_NAME "HazorBurn"
    MACOSX_BUNDLE_BUNDLE_NAME "Hazor Burn"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.rincolabs.HazorBurn"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")

include(GNUInstallDirs)
install(TARGETS Hazor
    BUNDLE DESTINATION .
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(UNIX AND NOT APPLE)
    install(FILES packaging/linux/com.rincolabs.HazorBurn.desktop
        DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES packaging/linux/com.rincolabs.HazorBurn.metainfo.xml
        DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo")
    install(FILES src/resources/icons/app-icon.png
        DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/128x128/apps"
        RENAME com.rincolabs.HazorBurn.png)
endif()

# Theme sources — object library for reuse by tests
set(THEME_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/Theme.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/Theme.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ClassicTheme.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ClassicTheme.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/DarkerTheme.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/DarkerTheme.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ThemeManager.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ThemeManager.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ComponentStyle.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ComponentStyle.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/QtTheme.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ThemeBuilder.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ThemeBuilder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ScrollBarStyle.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme/ScrollBarStyle.cpp
)
add_library(theme_lib STATIC ${THEME_SOURCES})
target_include_directories(theme_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(theme_lib PUBLIC Qt6::Widgets)

# ── Clipper2 (vendored source, BSL-1.0) ─────────────────────────
# Polygon offsetting (kerf, §B.7) and boolean ops (hatch containment/clip,
# §B.7). Vendored as plain C++ source under 3rdparty-src/ (tracked in git,
# unlike the prebuilt-artifact cache /3rdparty/ -- see
# 3rdparty-src/clipper2/PROVENANCE.md), per CAM-ARCHITECTURE.md §G.4. No Qt,
# no app dependency beyond the standard library.
set(CLIPPER2_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty-src/clipper2)
add_library(clipper2_lib STATIC
    ${CLIPPER2_DIR}/src/clipper.engine.cpp
    ${CLIPPER2_DIR}/src/clipper.offset.cpp
    ${CLIPPER2_DIR}/src/clipper.rectclip.cpp
    ${CLIPPER2_DIR}/src/clipper.triangulation.cpp
)
target_include_directories(clipper2_lib PUBLIC ${CLIPPER2_DIR}/include)

# ── libdxfrw (vendored source, GPL-2.0-or-later) ────────────────
# The DXF reader behind io/import/DxfVectorImportAdapter. Plain C++ with its
# own codepage tables and no libiconv, so it compiles in-tree with the same
# toolchain as the app -- which is what makes the Windows cross build free.
# See 3rdparty-src/libdxfrw/PROVENANCE.md, including why the DWG reader is
# vendored but NOT in this list, and why three dwg* files nevertheless are.
set(LIBDXFRW_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty-src/libdxfrw)
add_library(dxfrw_lib STATIC
    ${LIBDXFRW_DIR}/src/libdxfrw.cpp
    ${LIBDXFRW_DIR}/src/drw_base.cpp
    ${LIBDXFRW_DIR}/src/drw_classes.cpp
    ${LIBDXFRW_DIR}/src/drw_entities.cpp
    ${LIBDXFRW_DIR}/src/drw_header.cpp
    ${LIBDXFRW_DIR}/src/drw_objects.cpp
    ${LIBDXFRW_DIR}/src/intern/drw_dbg.cpp
    ${LIBDXFRW_DIR}/src/intern/drw_textcodec.cpp
    ${LIBDXFRW_DIR}/src/intern/dxfreader.cpp
    ${LIBDXFRW_DIR}/src/intern/dxfwriter.cpp
    ${LIBDXFRW_DIR}/src/intern/dwgbuffer.cpp
    ${LIBDXFRW_DIR}/src/intern/dwgutil.cpp
    ${LIBDXFRW_DIR}/src/intern/rscodec.cpp
)
target_include_directories(dxfrw_lib PUBLIC ${LIBDXFRW_DIR}/src)
# Vendored third-party C++: do not fail this project's build on a warning
# upstream is entitled to, and do not bury Hazor's own warnings under it.
if(MSVC)
    target_compile_options(dxfrw_lib PRIVATE /W0)
else()
    target_compile_options(dxfrw_lib PRIVATE -w)
endif()

# ── Potrace (vendored source, GPL-2.0-or-later) ─────────────────
# The bitmap tracer behind trace/ImageTracer (Trace Image). ONLY the library
# half of upstream is vendored -- the four sources Makefile.am calls
# `libsources` -- so none of the frontend (PBM/PGM readers, the EPS/PDF/DXF/SVG
# backends, zlib compression, getopt) comes along. Pure C89 with no dependency
# beyond libm, which is what makes the MinGW cross build free; see
# 3rdparty-src/potrace/PROVENANCE.md.
set(POTRACE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty-src/potrace)
add_library(potrace_lib STATIC
    ${POTRACE_DIR}/src/curve.c
    ${POTRACE_DIR}/src/decompose.c
    ${POTRACE_DIR}/src/trace.c
    ${POTRACE_DIR}/src/potracelib.c
)
target_include_directories(potrace_lib PUBLIC ${POTRACE_DIR}/src)
# Upstream reaches these through the autoconf config.h it has no business
# generating inside this build: VERSION is what potrace_version() returns (a
# link error without it) and HAVE_INTTYPES_H is what gets <inttypes.h> included
# for the uint64_t decompose.c counts areas in. Everything else config.h.in
# carries is frontend-only. PRIVATE: neither name is part of the API, and
# VERSION in particular must not leak into Hazor's own translation units.
target_compile_definitions(potrace_lib PRIVATE VERSION="1.16" HAVE_INTTYPES_H=1)
if(NOT WIN32)
    target_link_libraries(potrace_lib PUBLIC m)
endif()
# Vendored third-party C: do not fail this project's build on a warning
# upstream is entitled to, and do not bury Hazor's own warnings under it.
if(MSVC)
    target_compile_options(potrace_lib PRIVATE /W0)
else()
    target_compile_options(potrace_lib PRIVATE -w)
endif()

# ── Lexbor CSS (vendored source, Apache-2.0) ────────────────────
# The CSS cascade for SVG import: tokenizer, stylesheet/declaration parser,
# selector grammar and specificity (shape/SvgCssStyleSheet.cpp). Only
# core/ + css/ + one port are vendored -- css/ depends on core/ and nothing
# else, so html/dom/encoding/unicode (19 MB, no caller here) stay out. See
# 3rdparty-src/lexbor/PROVENANCE.md, including why lexbor/selectors is NOT
# part of the subset.
#
# GLOBbed rather than listed: this is upstream source re-synced as a whole
# directory, so a file list here would be a second thing to update on every
# version bump and would fail by omission (a missing .c is a link error far
# from the change). CONFIGURE_DEPENDS so adding one on re-sync re-runs CMake.
set(LEXBOR_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty-src/lexbor)
file(GLOB_RECURSE LEXBOR_SOURCES CONFIGURE_DEPENDS
    ${LEXBOR_DIR}/source/lexbor/core/*.c
    ${LEXBOR_DIR}/source/lexbor/css/*.c
)
# core/ reaches its three platform calls (memory, fs, perf) through a port
# directory that upstream picks by platform; exactly one may be compiled or
# the symbols collide.
if(WIN32)
    file(GLOB LEXBOR_PORT_SOURCES
        ${LEXBOR_DIR}/source/lexbor/ports/windows_nt/lexbor/core/*.c)
else()
    file(GLOB LEXBOR_PORT_SOURCES
        ${LEXBOR_DIR}/source/lexbor/ports/posix/lexbor/core/*.c)
endif()
add_library(lexbor_lib STATIC ${LEXBOR_SOURCES} ${LEXBOR_PORT_SOURCES})
# PUBLIC: LEXBOR_STATIC is part of the ABI, not a build detail. Without it
# core/def.h marks the public API __declspec(dllimport) on Windows, so a
# consumer that forgets it links against import stubs that do not exist.
target_compile_definitions(lexbor_lib PUBLIC LEXBOR_STATIC)
target_include_directories(lexbor_lib PUBLIC ${LEXBOR_DIR}/source)
# Upstream's port.conf asks for _DEFAULT_SOURCE (and _POSIX_C_SOURCE on
# posix, for clock_gettime). glibc already exposes clock_gettime under
# _DEFAULT_SOURCE, which it defines by default, and narrowing to
# _POSIX_C_SOURCE alone would hide the extras the rest of core/ uses -- so
# only the broader of the two is set.
if(NOT WIN32)
    target_compile_definitions(lexbor_lib PRIVATE _DEFAULT_SOURCE)
endif()
# Vendored third-party C: do not fail this project's build on a warning
# upstream is entitled to, and do not bury Hazor's own warnings under it.
if(MSVC)
    target_compile_options(lexbor_lib PRIVATE /W0)
else()
    target_compile_options(lexbor_lib PRIVATE -w)
endif()

# ── RmlUi GL3 renderer backend (vendored source, MIT) ───────────
# Upstream ships this as source meant to be compiled directly into a
# consuming application (there is no installable "RmlRenderer" library), so
# it is vendored here rather than prebuilt -- see
# 3rdparty-src/rmlui-backend/PROVENANCE.md. Used by every RmlUi view
# (src/ui/rmlui/RmlUiRuntime.cpp owns the one interface built from it).
set(RMLUI_BACKEND_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty-src/rmlui-backend)
add_library(rmlui_backend_lib STATIC ${RMLUI_BACKEND_DIR}/RmlUi_Renderer_GL3.cpp)
target_include_directories(rmlui_backend_lib PUBLIC ${RMLUI_BACKEND_DIR})
target_link_libraries(rmlui_backend_lib PUBLIC rmlui_prebuilt)
if(UNIX)
    # The bundled GLAD loader resolves GL entry points at runtime via dlopen.
    target_link_libraries(rmlui_backend_lib PUBLIC ${CMAKE_DL_LIBS})
endif()
if(MSVC)
    target_compile_options(rmlui_backend_lib PRIVATE /W0)
else()
    target_compile_options(rmlui_backend_lib PRIVATE -w)
endif()

# ── CAM: geometry library (CAM-ARCHITECTURE.md §C.1) ────────────
# Units, work-space points/rects/paths, curve flattening. Qt6::Core only
# for everything except PathConvert (Qt6::Gui, for the one-way adapter
# from core/ShapeTypes.hpp — see PathConvert.hpp) — no Widgets, no OpenGL,
# no OpenCV, so a CAM unit test links in seconds and runs headless.
set(GEOM_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Units.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/PointUm.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/RectUm.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/WorkSpaceMapping.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Path.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Path.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Flatten.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Flatten.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/PathConvert.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/PathConvert.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Offset.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Offset.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/ContourRole.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Contour.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/geometry/Contour.cpp
)
add_library(geom_lib STATIC ${GEOM_SOURCES})
target_include_directories(geom_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(geom_lib PUBLIC Qt6::Core Qt6::Gui clipper2_lib)

# ── CAM: machine library (CAM-ARCHITECTURE.md §C.1) ─────────────
# Machine coordinate transform for now (MachineView); gains
# MachineProfile/MachineHardware/ControllerCapabilities/registry as later
# phase-1 steps land. Depends on geom_lib directly (not only transitively
# through cam_lib, per the module map) because MachineView only needs
# PointUm/Units, nothing cam_lib-specific.
set(MACHINE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineView.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineView.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineHardware.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/TransportConfig.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/UserMachineConfig.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/CalibrationData.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/DeviceIdentity.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/ControllerSettingsSnapshot.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineProfile.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineStore.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/MachineStore.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/VirtualMachine.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/profile/VirtualMachine.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/calibration/CalibrationHelpers.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/calibration/CalibrationHelpers.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/capabilities/ControllerCapabilities.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/jobs/JobValidator.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/jobs/JobValidator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/jobs/JobPlacement.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/jobs/JobPlacement.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/CompiledJob.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/IJobCompiler.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/DeviceConsoleLog.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/DeviceConsoleLog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/IDeviceSession.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/IControllerBackend.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/ControllerRegistry.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/controller/ControllerRegistry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/Spooler.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/Spooler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/MotionSample.hpp
    # The device thread: transport + session + spooler, off the UI thread.
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/DeviceLink.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/DeviceLink.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/MachineController.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/execution/MachineController.cpp
    # The safety layer (docs/SAFETY-LAYER.md): protocol-neutral by
    # construction -- the GRBL decoder lives in grbl_lib, below.
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/CommandIntent.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/ICommandInterpreter.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/SafetyEnvelope.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/SafetyEnvelope.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/CommandGuard.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/safety/CommandGuard.cpp
)
add_library(machine_lib STATIC ${MACHINE_SOURCES})
target_include_directories(machine_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# Per the module map (§C.1) machine_lib depends on cam_lib; linked once
# cam_lib exists, below. geom_lib is also linked directly (not just
# transitively through cam_lib) because MachineView only ever needed
# PointUm/Units, nothing cam_lib-specific.
target_link_libraries(machine_lib PUBLIC geom_lib Qt6::Core)

# ── CAM: operations library (CAM-ARCHITECTURE.md §C.1, §C.5) ───
# Operation/ObjectRef/OperationParams + the on-demand object->operations
# back-index. Qt6::Gui (not just Core) because Operation::color is QColor
# (§C.5's palette-driven classification, §B.10) — still header-light value
# types, no Widgets/OpenGL/OpenCV, so this stays headless-testable.
set(OPS_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/ObjectRef.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/OperationParams.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/Operation.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/OperationLabels.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/OperationSemanticColors.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/OperationStore.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/operations/OperationStore.cpp
)
add_library(ops_lib STATIC ${OPS_SOURCES})
target_include_directories(ops_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(ops_lib PUBLIC geom_lib Qt6::Core Qt6::Gui)

# ── CAM: cam library (CAM-ARCHITECTURE.md §C.1, §C.6, §C.7) ────
# The Toolpath IR + stages 1 (resolve/reify), 3 (vector contour generation)
# and 4 (pass expansion only — no travel optimization/inner-first yet,
# phase 2). JobSnapshot.cpp reads core/Document.hpp + LayerTreeNode.hpp
# (headers only — it never calls a non-inline Document/LayerTreeNode/Layer
# method, so no core .cpp needs linking here; see JobSnapshot.cpp's own
# comments if that stops being true).
set(CAM_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/Toolpath.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/JobSnapshot.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/JobSnapshot.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/ToolpathBuilder.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/ToolpathBuilder.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/GraySource.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/DitheredRaster.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/Dither.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/Dither.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/RasterConvert.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/RasterConvert.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/RasterScan.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/raster/RasterScan.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/ContourGen.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/ContourGen.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/FillGen.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/FillGen.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/OffsetFillGen.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/vector/OffsetFillGen.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/InnerFirst.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/InnerFirst.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/TravelOptimize.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/TravelOptimize.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/OverlapRemove.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/OverlapRemove.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/Estimate.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/Estimate.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/Placement.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cam/planning/Placement.cpp
)
add_library(cam_lib STATIC ${CAM_SOURCES})
target_include_directories(cam_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(cam_lib PUBLIC geom_lib ops_lib Qt6::Core Qt6::Gui)
target_link_libraries(machine_lib PUBLIC cam_lib)

# ── CAM: transport library (CAM-ARCHITECTURE.md §C.1, §C.8, §D.1) ──
# Bytes and connection lifecycle only (ITransport) + three adapters
# (Mock/Serial/Tcp) — no G-code, no laser, no MachineProfile. Deliberately
# does NOT link machine_lib (per the module map): TransportConfig.hpp is
# header-only, reached through the shared src/ include path below, so this
# stays a leaf with exactly the deps the architecture doc lists for it.
set(TRANSPORT_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/ITransport.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/MockTransport.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/MockTransport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/SerialTransport.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/SerialTransport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/TcpTransport.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/TcpTransport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/SimulatorTransport.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/SimulatorTransport.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/DeviceDiscovery.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/transport/DeviceDiscovery.cpp
)
add_library(transport_lib STATIC ${TRANSPORT_SOURCES})
target_include_directories(transport_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(transport_lib PUBLIC Qt6::Core Qt6::Network Qt6::SerialPort)

# ── Embedded grblHAL firmware (the Hazor Virtual Machine's controller) ──
# The real grblHAL firmware and the simulated MCU it runs on, compiled INTO
# the application as one static C library: no child process, no virtual
# serial port, no sockets. Hazor drives its lifecycle and exchanges GRBL
# bytes with it through hazor_sim.h.
#
# Two halves with deliberately different ownership:
#   src/machine/simulator/  the simulated hardware layer -- Hazor owns and
#                           modifies it (see its PROVENANCE.md)
#   3rdparty/grblhal/       the firmware itself, unmodified, pinned by commit
#                           in scripts/build/versions.sh and fetched once by
#                           scripts/build/fetch-grblhal.sh
set(GRBLHAL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/grblhal)
set(GRBLHAL_SIM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/simulator)

if(NOT EXISTS ${GRBLHAL_DIR}/grbl/grbllib.c)
    message(FATAL_ERROR
        "grblHAL firmware sources are missing under ${GRBLHAL_DIR}. "
        "Run ./scripts/build/fetch-grblhal.sh once.")
endif()

# Upstream's own source lists, reused verbatim so that bumping the pinned
# commit picks up firmware files that were added or removed instead of
# silently dropping them. They declare INTERFACE targets whose sources
# propagate into every consumer, which is why they are linked PRIVATE below:
# otherwise the firmware's .c files would be compiled into the application
# too, and the one-instance-per-process rule would be violated by the linker.
include(${GRBLHAL_DIR}/grbl/CMakeLists.txt)
include(${GRBLHAL_DIR}/sdcard/CMakeLists.txt)

if(WIN32)
    set(GRBLHAL_SIM_PLATFORM_SOURCES ${GRBLHAL_SIM_DIR}/platform_windows.c)
    # winmm: timeBeginPeriod(1), without which the simulator's control frame
    # jitters by a whole ~15 ms scheduler quantum. ws2_32: simulator.c still
    # carries upstream's socket writer, unused here but referenced.
    set(GRBLHAL_SIM_PLATFORM_LIBS ws2_32 winmm)
    set(GRBLHAL_SIM_PLATFORM_DEFINE PLATFORM_WINDOWS)
else()
    set(GRBLHAL_SIM_PLATFORM_SOURCES ${GRBLHAL_SIM_DIR}/platform_linux.c)
    set(GRBLHAL_SIM_PLATFORM_LIBS rt pthread)
    set(GRBLHAL_SIM_PLATFORM_DEFINE PLATFORM_LINUX)
endif()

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
    ${GRBLHAL_SIM_PLATFORM_SOURCES}
)

# hazor_sim.h (lifecycle, UART) and sim_trace.h (motion telemetry) are the only
# headers a consumer needs; the firmware's own headers stay PRIVATE so no C++
# translation unit can reach `hal`/`sys` directly.
target_include_directories(grblhal_sim_lib
    PUBLIC  ${GRBLHAL_SIM_DIR}
    PRIVATE ${GRBLHAL_DIR}
)
target_link_libraries(grblhal_sim_lib
    PRIVATE grbl sdcard
    PUBLIC  m ${GRBLHAL_SIM_PLATFORM_LIBS}
)
# F_CPU is the simulated MCU's clock, the unit the master clock and the baud
# divisor are expressed in. -fno-strict-aliasing is upstream's requirement:
# the ISR handlers run on a different host thread than the firmware loop and
# the peripheral emulation type-puns heavily.
target_compile_definitions(grblhal_sim_lib PRIVATE F_CPU=16000000 ${GRBLHAL_SIM_PLATFORM_DEFINE})
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(grblhal_sim_lib PRIVATE -fno-strict-aliasing)
endif()

# The Qt bridge over that C library: firmware lifecycle, and bytes carried
# between the firmware's native threads and Qt's. Qt6::Core only -- it has no
# idea what GRBL is, which is what keeps the protocol in one place
# (GrblSession) for both real and virtual machines.
set(SIM_SOURCES
    ${GRBLHAL_SIM_DIR}/SimulatorEngine.hpp
    ${GRBLHAL_SIM_DIR}/SimulatorEngine.cpp
    ${GRBLHAL_SIM_DIR}/SimProvisioning.hpp
    ${GRBLHAL_SIM_DIR}/SimProvisioning.cpp
    ${GRBLHAL_SIM_DIR}/MotionTrace.hpp
    ${GRBLHAL_SIM_DIR}/MotionTrace.cpp
    ${GRBLHAL_SIM_DIR}/SimDiagnostics.hpp
    ${GRBLHAL_SIM_DIR}/SimDiagnostics.cpp
    ${GRBLHAL_SIM_DIR}/OfflineSimulator.hpp
    ${GRBLHAL_SIM_DIR}/OfflineSimulator.cpp
)
add_library(sim_lib STATIC ${SIM_SOURCES})
target_include_directories(sim_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# Qt6::Gui for the headers only: OfflineSimulator streams a CompiledJob, and
# that header reaches cam::Toolpath -> operations/Operation.hpp -> QColor. No
# GUI type appears in sim_lib's own code.
# machine_lib for MachineView: the firmware's step counters are device space,
# and the trace maps them back to work space before anyone draws them. No
# cycle -- machine_lib knows nothing of transport_lib or sim_lib.
target_link_libraries(sim_lib PUBLIC Qt6::Core Qt6::Gui machine_lib PRIVATE grblhal_sim_lib)

# SimulatorTransport is one of transport_lib's adapters (declared above with
# Mock/Serial/Tcp), so the embedded firmware reaches the application the same
# way a serial port does. Linked here rather than at the set() because sim_lib
# has to exist first.
target_link_libraries(transport_lib PUBLIC sim_lib)

# ── Offline simulation: the Preview's pre-calculated timeline ──────
# Above machine_lib and sim_lib rather than inside either: it runs the embedded
# firmware (sim_lib) over a CompiledJob (machine_lib) to produce a timeline, and
# neither of those two should learn about the other to make that possible. It
# knows nothing about GRBL -- the caller hands it an already-compiled job.
set(SIMULATION_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/simulation/SimulationTimeline.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/simulation/SimulationTimeline.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/simulation/SimulationBuilder.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/simulation/SimulationBuilder.cpp
)
add_library(simulation_lib STATIC ${SIMULATION_SOURCES})
target_include_directories(simulation_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(simulation_lib PUBLIC machine_lib sim_lib Qt6::Core Qt6::Concurrent)

# ── CAM: GRBL backend (CAM-ARCHITECTURE.md §D.1, §D.2) ─────────
# The only controller family this plan ships (§F, §H) -- GrblCompiler
# (IJobCompiler), GrblSession (IDeviceSession, handshake + flow control),
# GrblBackend (IControllerBackend, the registry entry). Depends on both
# machine_lib and transport_lib per the module map (§C.1): it is the
# layer that actually constructs a SerialTransport/TcpTransport and wires
# it to a GrblSession.
set(GRBL_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblDialect.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblSettings.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblSettingsCatalog.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblSettingsCatalog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblStatusParser.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblStatusParser.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblCompiler.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblCompiler.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblCommandInterpreter.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblCommandInterpreter.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblSession.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblSession.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblBackend.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblBackend.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblIdentifier.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/controller/backends/grbl/GrblIdentifier.cpp
)
add_library(grbl_lib STATIC ${GRBL_SOURCES})
target_include_directories(grbl_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(grbl_lib PUBLIC machine_lib transport_lib Qt6::Core)

# ── Machine discovery library ───────────────────────────────
# MachineDiscovery: drives GrblIdentifier (grbl_lib) across every USB
# candidate port enumerated by DeviceDiscovery (transport_lib) to find and
# classify compatible controllers for the Add Machine wizard's Discover
# step. No protocol/transport knowledge of its own -- see the module map
# (§C.1) for why that stays in grbl_lib/transport_lib.
set(DISCOVERY_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/discovery/MachineDiscovery.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/machine/discovery/MachineDiscovery.cpp
)
add_library(discovery_lib STATIC ${DISCOVERY_SOURCES})
target_include_directories(discovery_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(discovery_lib PUBLIC grbl_lib)

# ── Testing ──────────────────────────────────────────────────
# The test suite is a project of its own (tests/CMakeLists.txt): it compiles
# only the src/ sources each test needs, so it is configured and built
# separately rather than as a subdirectory of this build.
#
#   ./scripts/tests.sh && ./scripts/run-tests.sh
