# Override the pinned source explicitly with FETCHCONTENT_SOURCE_DIR_XBE_SDK.
include(FetchContent)
FetchContent_Declare(xbe_sdk GIT_REPOSITORY https://github.com/falk/XboxXBERecomp.git GIT_TAG 1169e984a60ae287dfaba731cd96479643994672)
FetchContent_MakeAvailable(xbe_sdk)
