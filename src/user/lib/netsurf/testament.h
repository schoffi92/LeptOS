/*
 * NetSurf's "revision testament" (shown by about:testament), for the
 * LeptOS build.
 *
 * Upstream writes this file at build time with tools/git-testament.pl. We
 * do not: the script records who built NetSurf and where (the user name,
 * the host name, the source path), and inside a git checkout it describes
 * that checkout -- ours is the whole LeptOS tree, not NetSurf's. These are
 * the values it gives a NetSurf built from a release tarball, without the
 * personal ones.
 */
#ifndef NETSURF_REVISION_TESTAMENT
#define NETSURF_REVISION_TESTAMENT "leptos-netsurf-3.11"

#define USERNAME "LeptOS"
#define GECOS "LeptOS build"
#define WT_ROOT "third_party/netsurf/netsurf"
#define WT_HOSTNAME "LeptOS"
#define WT_COMPILEDATE __DATE__
#define WT_BRANCHPATH "3.11 release (LeptOS)"
#define WT_NO_GIT 1
#define WT_REVID "release-3.11"
#define WT_MODIFIED 0
#define WT_MODIFICATIONS { { "", "" } }

#endif
