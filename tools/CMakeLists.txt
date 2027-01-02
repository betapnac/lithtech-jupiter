cmake_minimum_required (VERSION 2.8)
project (Lithtech_Tools)

if(WIN32 AND MSVC)
	set(CMAKE_MFC_FLAG 1)
	add_definitions(-D_MBCS -D_AFX_NO_DAO_SUPPORT -D_WINSOCK_DEPRECATED_NO_WARNINGS -D_CRT_SECURE_NO_WARNINGS -D_SILENCE_STDEXT_HASH_DEPRECATION_WARNINGS)
	add_compile_options(/Zc:forScope- /Zc:strictStrings- /wd4996)
endif()

set(LT_ROOT "${CMAKE_SOURCE_DIR}")
set(DX_SDK_DIR "e:/modcf/shader/ltjs-master/directx")
set(DX7_INC_DIR "${CMAKE_BINARY_DIR}/dx7_inc")

# ---------------------------------------------------------------------------
# Helper static libraries for tools
# ---------------------------------------------------------------------------
file(GLOB LTA_SRCS "${LT_ROOT}/libs/ltamgr/*.cpp")
add_library(Lib_Tools_LTA STATIC ${LTA_SRCS})
target_include_directories(Lib_Tools_LTA PUBLIC
	"${LT_ROOT}/libs/ltamgr"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/lith")

file(GLOB DIBMGR_SRCS "${LT_ROOT}/libs/dibmgr/*.cpp")
add_library(Lib_Tools_DibMgr STATIC ${DIBMGR_SRCS})
target_include_directories(Lib_Tools_DibMgr PUBLIC
	"${LT_ROOT}/libs/dibmgr"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/sdk/inc")
set_target_properties(Lib_Tools_DibMgr PROPERTIES COMPILE_DEFINITIONS "WIN32;_WINDOWS")

add_library(Lib_Tools_GenRegMgr STATIC "${LT_ROOT}/libs/genregmgr/genregmgr.cpp")
target_include_directories(Lib_Tools_GenRegMgr PUBLIC
	"${LT_ROOT}/libs/genregmgr"
	"${LT_ROOT}/libs/lith")

# DEdit uses full MFC (CRect/CPoint/CString), so build ButeMgr without -D_NOMFC
add_library(ButeMgr_MFC STATIC
	"${LT_ROOT}/libs/ButeMgr/arange.cpp"
	"${LT_ROOT}/libs/ButeMgr/avector.cpp"
	"${LT_ROOT}/libs/ButeMgr/butemgr.cpp"
	"${LT_ROOT}/libs/ButeMgr/stdafx.cpp")
target_include_directories(ButeMgr_MFC PUBLIC
	"${LT_ROOT}/libs/ButeMgr"
	"${LT_ROOT}/libs/CryptMgr"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/sdk/inc")

# ---------------------------------------------------------------------------
# Common tool shared source lists (compiled per-target for macro correctness)
# ---------------------------------------------------------------------------
set(SHARED_WORLD_SRCS
	"${LT_ROOT}/tools/shared/world/BasePoly.cpp"
	"${LT_ROOT}/tools/shared/world/EditBrush.cpp"
	"${LT_ROOT}/tools/shared/world/EditObjects.cpp"
	"${LT_ROOT}/tools/shared/world/EditPlane.cpp"
	"${LT_ROOT}/tools/shared/world/EditPoly.cpp"
	"${LT_ROOT}/tools/shared/world/EditRegion.cpp"
	"${LT_ROOT}/tools/shared/world/LTTexture.cpp"
	"${LT_ROOT}/tools/shared/world/node_ops.cpp"
	"${LT_ROOT}/tools/shared/world/PrefabMgr.cpp"
	"${LT_ROOT}/tools/shared/world/PrefabRef.cpp"
	"${LT_ROOT}/tools/shared/world/PropList.cpp"
	"${LT_ROOT}/tools/shared/world/s3tc_compress.cpp"
	"${LT_ROOT}/tools/shared/world/SpriteFile.cpp"
	"${LT_ROOT}/tools/shared/world/TexturedPlane.cpp"
	"${LT_ROOT}/tools/shared/world/UVtoOPQ.cpp"
	"${LT_ROOT}/tools/shared/world/WorldNode.cpp"
)

set(SHARED_PACKER_UI_SRCS
	"${LT_ROOT}/tools/shared/packer/PackerProperty.cpp"
	"${LT_ROOT}/tools/shared/packer/PackerPropList.cpp"
)

# ---------------------------------------------------------------------------
# 1. LithRez.exe
# ---------------------------------------------------------------------------
add_executable(LithRez
	"${LT_ROOT}/tools/LithRez/lithrez.cpp")
target_include_directories(LithRez PRIVATE
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/rezmgr"
	"${LT_ROOT}/libs/lith")
target_link_libraries(LithRez
	Lib_RezMgr
	Lib_Lith
	"${LT_ROOT}/sdk/lib/TdGuard.lib"
	legacy_stdio_definitions)
set_target_properties(LithRez PROPERTIES
	LINK_FLAGS "/NODEFAULTLIB:LIBC /SAFESEH:NO")

# ---------------------------------------------------------------------------
# 2. winpacker.exe
# ---------------------------------------------------------------------------
file(GLOB WINPACKER_SRCS "${LT_ROOT}/tools/winpacker/*.cpp")
add_executable(winpacker WIN32
	${WINPACKER_SRCS}
	"${LT_ROOT}/tools/winpacker/winpacker.rc"
	"${LT_ROOT}/tools/shared/packer/AssociatePacker.cpp"
	${SHARED_PACKER_UI_SRCS})
target_include_directories(winpacker PRIVATE
	"${LT_ROOT}/tools/winpacker"
	"${LT_ROOT}/tools/shared/packer"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/libs/stdlith")
target_link_libraries(winpacker
	Lib_Lith
	Lib_StdLith
	"${LT_ROOT}/sdk/lib/TdGuard.lib"
	winmm
	legacy_stdio_definitions)
set_target_properties(winpacker PROPERTIES
	COMPILE_DEFINITIONS "WIN32;_WINDOWS"
	LINK_FLAGS "/NODEFAULTLIB:LIBC /SAFESEH:NO /LARGEADDRESSAWARE")

# ---------------------------------------------------------------------------
# 3. WorldPacker.dll (PreProcessor)
# ---------------------------------------------------------------------------
file(GLOB PREPROC_ROOT_SRCS "${LT_ROOT}/tools/PreProcessor/*.cpp")
list(REMOVE_ITEM PREPROC_ROOT_SRCS "${LT_ROOT}/tools/PreProcessor/LightFragmentMaker.cpp")
file(GLOB PREPROC_PC_SRCS "${LT_ROOT}/tools/PreProcessor/Packer_PC/*.cpp")
file(GLOB PREPROC_NV_SRCS "${LT_ROOT}/tools/PreProcessor/Packer_PC/NvTriStrip/*.cpp")
file(GLOB PREPROC_WIN_SRCS "${LT_ROOT}/tools/PreProcessor/Win/*.cpp")

set(PREPROC_ENGINE_SRCS
	"${LT_ROOT}/tools/shared/engine/bdefs.cpp"
	"${LT_ROOT}/tools/shared/engine/bindmgr.cpp"
	"${LT_ROOT}/tools/shared/engine/classbind.cpp"
	"${LT_ROOT}/tools/shared/engine/conparse.cpp"
	"${LT_ROOT}/tools/shared/engine/converge.cpp"
	"${LT_ROOT}/tools/shared/engine/dhashtable.cpp"
	"${LT_ROOT}/tools/shared/engine/dtxmgr.cpp"
	"${LT_ROOT}/tools/shared/engine/genericprop_setup.cpp"
	"${LT_ROOT}/tools/shared/engine/genltstream.cpp"
	"${LT_ROOT}/tools/shared/engine/geomroutines.cpp"
	"${LT_ROOT}/tools/shared/engine/lightmap_compress.cpp"
	"${LT_ROOT}/tools/shared/engine/lightmap_planes.cpp"
	"${LT_ROOT}/tools/shared/engine/light_table.cpp"
	"${LT_ROOT}/tools/shared/engine/load_pcx.cpp"
	"${LT_ROOT}/tools/shared/engine/nexus.cpp"
	"${LT_ROOT}/tools/shared/engine/parse_world_info.cpp"
	"${LT_ROOT}/tools/shared/engine/pixelformat.cpp"
	"${LT_ROOT}/tools/shared/engine/streamsim.cpp"
	"${LT_ROOT}/tools/shared/engine/world_tree.cpp"
)

add_library(WorldPacker SHARED
	${PREPROC_ROOT_SRCS}
	${PREPROC_PC_SRCS}
	${PREPROC_NV_SRCS}
	${PREPROC_WIN_SRCS}
	${PREPROC_ENGINE_SRCS}
	${SHARED_WORLD_SRCS}
	${SHARED_PACKER_UI_SRCS}
	"${LT_ROOT}/tools/DEdit/draw/Navigator.cpp"
	"${LT_ROOT}/sdk/inc/LTEulerAngles.cpp"
	"${LT_ROOT}/sdk/inc/ltquatbase.cpp")
target_include_directories(WorldPacker PRIVATE
	"${LT_ROOT}/tools/PreProcessor"
	"${LT_ROOT}/tools/PreProcessor/Packer_PC"
	"${LT_ROOT}/tools/PreProcessor/Packer_PC/NvTriStrip"
	"${LT_ROOT}/tools/PreProcessor/Win"
	"${LT_ROOT}/tools/shared/engine"
	"${LT_ROOT}/tools/shared/world"
	"${LT_ROOT}/tools/shared/packer"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/ltamgr"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/rezmgr"
	"${LT_ROOT}/tools/DEdit/Lightmap"
	"${LT_ROOT}/tools/DEdit/draw"
	"${DX7_INC_DIR}")
target_link_libraries(WorldPacker
	Lib_Tools_LTA
	Lib_Lith
	Lib_StdLith
	Lib_RezMgr
	Lib_ZLib
	"${LT_ROOT}/libs/dtxmgr/s3tc.lib"
	"${LT_ROOT}/sdk/lib/TdGuard.lib"
	winmm
	ws2_32
	legacy_stdio_definitions)
set_target_properties(WorldPacker PROPERTIES
	COMPILE_DEFINITIONS "WIN32;_WINDOWS;_USRDLL;BDEFS_MFC;PREPROCESSOR_BUILD;PRE_FLOAT;MODEL_SUPPORT_ABC"
	LINK_FLAGS "/NODEFAULTLIB:LIBC /SAFESEH:NO")

# ---------------------------------------------------------------------------
# 4. Lib_Tools_Model (non-MFC) & DEdit.exe
# ---------------------------------------------------------------------------
add_library(Lib_Tools_Model STATIC
	"${LT_ROOT}/tools/shared/model/animtracker.cpp"
	"${LT_ROOT}/tools/shared/model/debug.cpp"
	"${LT_ROOT}/tools/shared/model/estring.cpp"
	"${LT_ROOT}/tools/shared/model/exportsys.cpp"
	"${LT_ROOT}/tools/shared/model/ltaScene.cpp"
	"${LT_ROOT}/tools/shared/model/model.cpp"
	"${LT_ROOT}/tools/shared/model/model_cleanup.cpp"
	"${LT_ROOT}/tools/shared/model/model_ops.cpp"
	"${LT_ROOT}/tools/shared/model/modelallocations.cpp"
	"${LT_ROOT}/tools/shared/model/transformmaker.cpp")
target_include_directories(Lib_Tools_Model PUBLIC
	"${LT_ROOT}/tools/shared/model"
	"${LT_ROOT}/tools/shared/engine"
	"${LT_ROOT}/tools/shared/world"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/ltamgr"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/libs/stdlith")
set_target_properties(Lib_Tools_Model PROPERTIES
	COMPILE_DEFINITIONS "WIN32;_WINDOWS;BDEFS_WINDOWS_H;MODEL_SUPPORT_ABC")

file(GLOB_RECURSE DEDIT_SRCS
	"${LT_ROOT}/tools/DEdit/*.cpp"
	"${LT_ROOT}/tools/DEdit/*.CPP")
file(GLOB DEDIT_LIGHTMAP_SRCS "${LT_ROOT}/tools/DEdit/Lightmap/*.cpp")
list(REMOVE_ITEM DEDIT_SRCS
	${DEDIT_LIGHTMAP_SRCS}
	"${LT_ROOT}/tools/DEdit/Dlgs/PropPageOptionsLighting.cpp"
	"${LT_ROOT}/tools/DEdit/Options/OptionsLighting.cpp"
	"${LT_ROOT}/tools/DEdit/Misc/TextureHelper.cpp"
	"${LT_ROOT}/tools/DEdit/Dlgs/AddObjectDlg.cpp"
	"${LT_ROOT}/tools/DEdit/Dlgs/AdvancedSelectPropertyDlg.cpp")

set(DEDIT_ENGINE_SRCS
	"${LT_ROOT}/tools/shared/engine/bdefs.cpp"
	"${LT_ROOT}/tools/shared/engine/bindmgr.cpp"
	"${LT_ROOT}/tools/shared/engine/classbind.cpp"
	"${LT_ROOT}/tools/shared/engine/concommand.cpp"
	"${LT_ROOT}/tools/shared/engine/conparse.cpp"
	"${LT_ROOT}/tools/shared/engine/converge.cpp"
	"${LT_ROOT}/tools/shared/engine/dhashtable.cpp"
	"${LT_ROOT}/tools/shared/engine/dtxmgr.cpp"
	"${LT_ROOT}/tools/shared/engine/genericprop_setup.cpp"
	"${LT_ROOT}/tools/shared/engine/genltstream.cpp"
	"${LT_ROOT}/tools/shared/engine/geomroutines.cpp"
	"${LT_ROOT}/tools/shared/engine/light_table.cpp"
	"${LT_ROOT}/tools/shared/engine/load_pcx.cpp"
	"${LT_ROOT}/tools/shared/engine/nexus.cpp"
	"${LT_ROOT}/tools/shared/engine/parse_world_info.cpp"
	"${LT_ROOT}/tools/shared/engine/pixelformat.cpp"
	"${LT_ROOT}/tools/shared/engine/streamsim.cpp"
	"${LT_ROOT}/tools/shared/engine/version_info.cpp"
	"${LT_ROOT}/tools/shared/engine/version_resource.cpp"
	"${LT_ROOT}/sdk/inc/LTEulerAngles.cpp"
	"${LT_ROOT}/sdk/inc/ltquatbase.cpp"
)

add_executable(DEdit WIN32
	${DEDIT_SRCS}
	"${LT_ROOT}/tools/DEdit/dedit.rc"
	${DEDIT_ENGINE_SRCS}
	${SHARED_WORLD_SRCS})
target_include_directories(DEdit PRIVATE
	"${LT_ROOT}/tools/DEdit"
	"${LT_ROOT}/tools/DEdit/Controls"
	"${LT_ROOT}/tools/DEdit/Dlgs"
	"${LT_ROOT}/tools/DEdit/Docs"
	"${LT_ROOT}/tools/DEdit/draw"
	"${LT_ROOT}/tools/DEdit/FileFormats"
	"${LT_ROOT}/tools/DEdit/Frames"
	"${LT_ROOT}/tools/DEdit/KeyAggregate"
	"${LT_ROOT}/tools/DEdit/LevelError"
	"${LT_ROOT}/tools/DEdit/Lightmap"
	"${LT_ROOT}/tools/DEdit/Misc"
	"${LT_ROOT}/tools/DEdit/ModelView"
	"${LT_ROOT}/tools/DEdit/MRCEXT"
	"${LT_ROOT}/tools/DEdit/Options"
	"${LT_ROOT}/tools/DEdit/Project"
	"${LT_ROOT}/tools/DEdit/RegionEdit"
	"${LT_ROOT}/tools/DEdit/Trackers"
	"${LT_ROOT}/tools/DEdit/Views"
	"${LT_ROOT}/tools/PreProcessor"
	"${LT_ROOT}/tools/shared/engine"
	"${LT_ROOT}/tools/shared/world"
	"${LT_ROOT}/tools/shared/model"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/ltamgr"
	"${LT_ROOT}/libs/dibmgr"
	"${LT_ROOT}/libs/ButeMgr"
	"${LT_ROOT}/libs/CryptMgr"
	"${LT_ROOT}/libs/RegMgr"
	"${LT_ROOT}/libs/genregmgr"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/rezmgr"
	"${LT_ROOT}/libs/dtxmgr"
	"C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/MSVC/14.52.37025/atlmfc/src/mfc"
	"${DX7_INC_DIR}")
target_link_libraries(DEdit
	Lib_Tools_Model
	Lib_Tools_LTA
	Lib_Tools_DibMgr
	Lib_Tools_GenRegMgr
	ButeMgr_MFC
	CryptMgr
	RegMgr
	Lib_Lith
	Lib_StdLith
	Lib_RezMgr
	Lib_ZLib
	"${LT_ROOT}/libs/dtxmgr/s3tc.lib"
	"${LT_ROOT}/sdk/lib/TdGuard.lib"
	d3d9
	winmm
	ws2_32
	vfw32
	legacy_stdio_definitions)
set_target_properties(DEdit PROPERTIES
	COMPILE_DEFINITIONS "WIN32;_WINDOWS;BDEFS_MFC;BDEFS_SIM;DALLOC_SIM;DIRECTEDITOR_BUILD;PRE_FLOAT;MODEL_SUPPORT_ABC"
	LINK_FLAGS "/NODEFAULTLIB:LIBC /SAFESEH:NO")

# ---------------------------------------------------------------------------
# 5. DatViewer.exe (Standalone D3D9 .DAT v85 Map Previewer)
# ---------------------------------------------------------------------------
add_executable(DatViewer WIN32
	"${LT_ROOT}/tools/DatViewer/main.cpp"
	"${LT_ROOT}/tools/DatViewer/DatLoader.cpp"
	"${LT_ROOT}/tools/DatViewer/TexCache.cpp"
	"${LT_ROOT}/tools/DatViewer/DatRenderer.cpp"
	"${LT_ROOT}/tools/DatViewer/DatViewer.rc"
	"${LT_ROOT}/tools/shared/engine/bdefs.cpp"
	"${LT_ROOT}/tools/shared/engine/conparse.cpp"
	"${LT_ROOT}/tools/shared/engine/dtxmgr.cpp"
	"${LT_ROOT}/tools/shared/engine/genltstream.cpp"
	"${LT_ROOT}/tools/shared/engine/geomroutines.cpp"
	"${LT_ROOT}/tools/shared/engine/lightmap_compress.cpp"
	"${LT_ROOT}/tools/shared/engine/load_pcx.cpp"
	"${LT_ROOT}/tools/shared/engine/pixelformat.cpp"
	"${LT_ROOT}/tools/shared/engine/simple_dalloc.cpp"
	"${LT_ROOT}/tools/shared/engine/streamsim.cpp"
	"${LT_ROOT}/tools/shared/world/SpriteFile.cpp"
	"${LT_ROOT}/tools/shared/world/s3tc_compress.cpp"
	"${LT_ROOT}/sdk/inc/LTEulerAngles.cpp"
	"${LT_ROOT}/sdk/inc/ltquatbase.cpp")
target_include_directories(DatViewer PRIVATE
	"${LT_ROOT}/tools/DatViewer"
	"${LT_ROOT}/tools/shared/engine"
	"${LT_ROOT}/tools/shared/world"
	"${LT_ROOT}/sdk/inc"
	"${LT_ROOT}/libs/lith"
	"${LT_ROOT}/libs/stdlith"
	"${LT_ROOT}/libs/rezmgr"
	"${DX7_INC_DIR}")
target_link_libraries(DatViewer
	Lib_Lith
	Lib_StdLith
	Lib_RezMgr
	"${LT_ROOT}/libs/dtxmgr/s3tc.lib"
	"${LT_ROOT}/sdk/lib/TdGuard.lib"
	d3d9
	winmm
	comdlg32
	comctl32
	shell32
	ole32
	legacy_stdio_definitions)
set_target_properties(DatViewer PROPERTIES
	COMPILE_DEFINITIONS "WIN32;_WINDOWS;BDEFS_WINDOWS_H;BDEFS_SIM"
	LINK_FLAGS "/NODEFAULTLIB:LIBC /SAFESEH:NO /LARGEADDRESSAWARE")

# ---------------------------------------------------------------------------
# 6. DtxView.exe (Modern Direct3D 9 + Dear ImGui .DTX Texture Viewer)
# ---------------------------------------------------------------------------
add_executable(DtxView WIN32
	"${LT_ROOT}/tools/DtxView/main.cpp"
	"${LT_ROOT}/tools/DtxView/DtxApp.cpp"
	"${LT_ROOT}/tools/DtxView/DtxImage.cpp"
	"${LT_ROOT}/tools/DtxView/DtxExporter.cpp"
	"${LT_ROOT}/tools/DtxView/DtxRenderer.cpp"
	"${LT_ROOT}/tools/DtxView/DtxView.rc"
	"${LT_ROOT}/tools/DtxView/res/DtxView.manifest"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/imgui.cpp"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/imgui_draw.cpp"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/imgui_tables.cpp"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/imgui_widgets.cpp"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/backends/imgui_impl_win32.cpp"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/backends/imgui_impl_dx9.cpp")
target_include_directories(DtxView PRIVATE
	"${LT_ROOT}/tools/DtxView"
	"${LT_ROOT}/tools/DtxView/third_party/imgui"
	"${LT_ROOT}/tools/DtxView/third_party/imgui/backends"
	"${LT_ROOT}/tools/shared/engine"
	"${LT_ROOT}/sdk/inc")
target_link_libraries(DtxView
	d3d9
	d3dcompiler
	windowscodecs
	dwmapi
	comdlg32
	shell32
	ole32
	imm32)
set_target_properties(DtxView PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	COMPILE_DEFINITIONS "WIN32;_WINDOWS;NOMINMAX"
	LINK_FLAGS "/SAFESEH:NO /LARGEADDRESSAWARE")
