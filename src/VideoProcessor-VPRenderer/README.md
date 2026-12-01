# VP Renderer (API 388 only)

VideoProcessor-VPRendererBeta.vcxproj builds the single supported VP Renderer.
The historical vprenderer-beta/VideoProcessorVPRendererBeta.dll path is retained
for configuration and installer compatibility. It links libplacebo-388.dll and
keeps its nine private runtime dependencies beside the plugin. API360 and the
former vprenderer/VideoProcessorVPRenderer.dll backend are retired and cannot be
built, packaged or selected. Old configured names migrate to VP Renderer.

Use tools/build_release.ps1 with the pinned v143/MSVC14.44.35207 x64 Release
build, and package via the current release manifest. Preserve prior user installs
and explicit rollback artifacts; do not mix dependency or shader-cache families.
