# Override the pinned source explicitly with FETCHCONTENT_SOURCE_DIR_XBE_SDK.
include(FetchContent)
FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/falk/XboxXBERecomp.git GIT_TAG a50f90f60389588b5407ac25c19bb21b6068d5d4)
FetchContent_MakeAvailable(xbe_sdk)
