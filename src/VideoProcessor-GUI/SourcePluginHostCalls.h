#pragma once

// VP's side of a source plugin's host calls. A present wait goes straight to
// the renderer DLL: the plugin's thread blocks, VP's GUI thread never does.

#include <cstdint>

#include <source_plugin/SourcePluginHostServices.h>
#include <vprenderer/LibplaceboPluginVideoRenderer.h>

class SourcePluginHostCalls final : public ISourcePluginHostServices
{
public:
	int32_t WaitPresented(uint64_t sourceFrame, uint32_t timeoutMs,
		vp_source_presented& out) override
	{
		return LibplaceboPluginVideoRenderer::SourceWaitPresented(sourceFrame, timeoutMs, out);
	}
};
