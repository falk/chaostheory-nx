# Override the pinned source explicitly with FETCHCONTENT_SOURCE_DIR_XBE_SDK.
include(FetchContent)
FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/falk/XboxXBERecomp.git GIT_TAG 824bd8e456c7e01715a98ce6a2de60425f8a2624)
FetchContent_MakeAvailable(xbe_sdk)
