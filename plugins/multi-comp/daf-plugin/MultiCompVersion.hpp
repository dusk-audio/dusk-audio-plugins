#pragma once
#ifndef MULTICOMP2_VERSION_MAJOR
# define MULTICOMP2_VERSION_MAJOR 0
#endif
#ifndef MULTICOMP2_VERSION_MINOR
# define MULTICOMP2_VERSION_MINOR 1
#endif
#ifndef MULTICOMP2_VERSION_PATCH
# define MULTICOMP2_VERSION_PATCH 0
#endif
#define MULTICOMP2_STRINGIFY_IMPL(x) #x
#define MULTICOMP2_STRINGIFY(x) MULTICOMP2_STRINGIFY_IMPL(x)
#define MULTICOMP2_VERSION_STRING MULTICOMP2_STRINGIFY(MULTICOMP2_VERSION_MAJOR) "." MULTICOMP2_STRINGIFY(MULTICOMP2_VERSION_MINOR) "." MULTICOMP2_STRINGIFY(MULTICOMP2_VERSION_PATCH)

// The version with the build behind it, "1.0.0 (7525a45b.ed518bbd)": in the panel behind the title and in the crash
// log, so a report can be matched to one build (#551). The header is written by this plug-in's own build
// (dusk_daf_add_build_id); a project that compiles these sources itself has none and shows the version alone.
#if __has_include("DuskBuildId.h")
# include "DuskBuildId.h"
#endif
#ifndef DUSK_BUILD_SUFFIX
# define DUSK_BUILD_SUFFIX ""
#endif
#define MULTICOMP2_BUILD_STRING MULTICOMP2_VERSION_STRING DUSK_BUILD_SUFFIX
