# Override the pinned source explicitly with FETCHCONTENT_SOURCE_DIR_XBE_SDK.
include(FetchContent)
FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/falk/XboxXBERecomp.git GIT_TAG 0551b3d12d09a7a85aad59bdc5d7ab88a581e090)
FetchContent_MakeAvailable(xbe_sdk)
