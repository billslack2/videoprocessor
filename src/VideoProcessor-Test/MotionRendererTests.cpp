#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/TemporalRenderer.h>
#include <vprenderer/VpShaderCache.h>
#include <vprenderer/FilmFiCadence.h>
#include <vprenderer/PackedRgbGpuUpload.h>
#include <vprenderer/NativeStatsOverlayPlacement.h>
#include <vprenderer/DisplayFrameCache.h>
#include <vprenderer/DisplayVsyncClock.h>
#include <vprenderer/InputAnalysisCadence.h>
#include <vprenderer/SourceUploadBatch.h>
#include <vprenderer/PlanarUpload.h>
#include <vprenderer/PresentationAnalysisBudget.h>
#include <vprenderer/AnalysisPerformanceWindow.h>
#include <vprenderer/OptionalAnalysisWorker.h>
#include <vprenderer/AlphaPresentationTelemetry.h>
#include <future>
#include <vprenderer/NlsPipelinePreparation.h>
#include <vprenderer/SubtitlePipelinePreparation.h>
#include <vprenderer/TemporalPresentationLedger.h>
#include <SubtitleCutPasteShader.h>
#include <vprenderer/LibplaceboRenderParameters.h>
#include <libplacebo/d3d11.h>
#include <vprenderer/D3D11PlanarStage.h>
#include <libplacebo/utils/upload.h>
#include <array>
#include <fstream>
#include <cstdint>
#include <type_traits>
#include "RendererProfileConfig.h"
#include <vector>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace {
struct GpuFixture {
    SubtitlePreparationRenderer preparation;
    pl_d3d11 device=nullptr;pl_renderer renderer=nullptr;pl_tex source=nullptr,target=nullptr,clean=nullptr,layer=nullptr,luma=nullptr,chroma=nullptr;
    pl_frame input{},output{},cleanInput{},p010Input{};TemporalRenderer temporal;
    GpuFixture(){
        pl_d3d11_params d{};d.allow_software=true;device=pl_d3d11_create(nullptr,&d);
        Assert::IsTrue(device!=nullptr,L"D3D11 fixture unavailable");renderer=pl_renderer_create(nullptr,device->gpu);
        pl_tex_params params{};params.w=64;params.h=64;
        params.format=pl_find_named_fmt(device->gpu,"rgba8");
        Assert::IsTrue(params.format!=nullptr,L"RGBA8 missing");
        params.sampleable=true;params.renderable=true;params.blit_src=true;params.blit_dst=true;
        params.host_writable=true;params.host_readable=true;
        source=pl_tex_create(device->gpu,&params);target=pl_tex_create(device->gpu,&params);
        const pl_fmt half=pl_find_named_fmt(device->gpu,"rgba16f");
        Assert::IsTrue(half!=nullptr,L"RGBA16F missing");params.format=half;
        clean=pl_tex_create(device->gpu,&params);layer=pl_tex_create(device->gpu,&params);
        Assert::IsTrue(clean&&layer,L"Composition texture allocation failed");
        Assert::IsTrue(source&&target,L"Texture allocation failed");
        input.num_planes=1;input.planes[0].texture=source;input.planes[0].components=4;
        for(int c=0;c<4;++c)input.planes[0].component_mapping[c]=c;
        input.repr=pl_color_repr_rgb;input.color=pl_color_space_srgb;input.crop={0,0,64,64};
        output=input;output.planes[0].texture=target;
        cleanInput=input;cleanInput.planes[0].texture=clean;cleanInput.repr.sys=PL_COLOR_SYSTEM_RGB;
        cleanInput.repr.levels=PL_COLOR_LEVELS_FULL;cleanInput.repr.alpha=PL_ALPHA_NONE;
    }
    ~GpuFixture(){temporal.Clear();preparation.Reset();if(device){pl_tex_destroy(device->gpu,&source);pl_tex_destroy(device->gpu,&target);pl_tex_destroy(device->gpu,&clean);pl_tex_destroy(device->gpu,&layer);pl_tex_destroy(device->gpu,&luma);pl_tex_destroy(device->gpu,&chroma);pl_renderer_destroy(&renderer);pl_d3d11_destroy(&device);}}
    void Upload(int gray,bool fields=false){
        std::vector<unsigned char> pixels(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x){const size_t o=(y*64+x)*4;
            pixels[o]=fields?(y%2?0:255):static_cast<unsigned char>(gray);
            pixels[o+1]=fields?0:static_cast<unsigned char>(gray);
            pixels[o+2]=fields?(y%2?255:0):static_cast<unsigned char>(gray);
        }
        pl_tex_transfer_params upload{};upload.tex=source;upload.ptr=pixels.data();
        Assert::IsTrue(pl_tex_upload(device->gpu,&upload));
    }
    void CreateP010AlternatingChroma(bool impulse=false){
        std::vector<uint16_t> y(64*64,uint16_t(500<<6));
        std::vector<uint16_t> uv(32*32*2);
        for(int row=0;row<32;++row)for(int col=0;col<32;++col){
            const size_t o=(row*32+col)*2;
            const int u=impulse?(row==16?900:512):(row%2?300:700);
            const int v=impulse?(row==16?100:512):(row%2?700:300);
            uv[o]=uint16_t(u<<6);uv[o+1]=uint16_t(v<<6);
        }
        pl_tex_params p{};p.w=p.h=64;p.sampleable=true;p.blit_src=true;p.blit_dst=true;
        p.format=pl_find_fmt(device->gpu,PL_FMT_UNORM,1,16,16,
            static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_BLITTABLE));
        Assert::IsTrue(p.format!=nullptr,L"P010 luma format unavailable");
        p.initial_data=y.data();luma=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(luma!=nullptr,L"P010 luma texture unavailable");
        p.w=p.h=32;
        p.format=pl_find_fmt(device->gpu,PL_FMT_UNORM,2,16,16,
            static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_BLITTABLE));
        Assert::IsTrue(p.format!=nullptr,L"P010 chroma format unavailable");
        p.initial_data=uv.data();chroma=pl_tex_create(device->gpu,&p);
        Assert::IsTrue(chroma!=nullptr,L"P010 chroma texture unavailable");
        p010Input.num_planes=2;
        p010Input.planes[0].texture=luma;p010Input.planes[0].components=1;
        p010Input.planes[0].component_mapping[0]=0;
        p010Input.planes[1].texture=chroma;p010Input.planes[1].components=2;
        p010Input.planes[1].component_mapping[0]=1;
        p010Input.planes[1].component_mapping[1]=2;
        p010Input.repr.sys=PL_COLOR_SYSTEM_BT_2020_NC;
        p010Input.repr.levels=PL_COLOR_LEVELS_LIMITED;
        p010Input.repr.alpha=PL_ALPHA_NONE;
        p010Input.repr.bits.sample_depth=16;p010Input.repr.bits.color_depth=10;
        p010Input.repr.bits.bit_shift=6;
        p010Input.color=pl_color_space_srgb;
        p010Input.color.transfer=PL_COLOR_TRC_PQ;
        p010Input.color.primaries=PL_COLOR_PRIM_BT_2020;
        p010Input.color.hdr.min_luma=0.005f;p010Input.color.hdr.max_luma=1000.0f;
        p010Input.crop={0,0,64,64};
    }
    void UploadFloatPixels(pl_tex texture,std::vector<float>& values){
        const pl_fmt format=texture->params.format;
        Assert::IsTrue(format->num_components==4,L"Expected a four-channel texture");
        pl_tex_transfer_params upload{};upload.tex=texture;
        if(format->texel_size==16 && format->host_bits[0]==32){
            upload.ptr=values.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&upload),L"Float32 host upload failed");
        }else if(format->texel_size==8 && format->host_bits[0]==16){
            std::vector<uint16_t> half(values.size());
            for(size_t i=0;i<values.size();++i)half[i]=values[i]>=1.0f?uint16_t(0x3c00):uint16_t(0);
            upload.ptr=half.data();
            Assert::IsTrue(pl_tex_upload(device->gpu,&upload),L"Float16 host upload failed");
        }else Assert::Fail(L"Unsupported RGBA16F host transfer layout");
    }
    void UploadComposition(bool white,int glyphColor){
        std::vector<float> background(64*64*4);
        std::vector<float> subtitle(64*64*4);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x){
            const size_t o=(y*64+x)*4;
            background[o]=background[o+1]=background[o+2]=white?1.0f:0.0f;
            background[o+3]=1.0f;
            if(x>=24&&x<40&&y>=24&&y<40&&glyphColor){
                subtitle[o+(glyphColor==1?0:2)]=1.0f;
                subtitle[o+3]=1.0f;
            }
        }
        UploadFloatPixels(clean,background);
        UploadFloatPixels(layer,subtitle);
    }
    void UploadFieldComposition(){
        std::vector<float> background(64*64*4);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x){
            const size_t o=(y*64+x)*4;
            background[o+(y%2?2:0)]=1.0f;
            background[o+3]=1.0f;
        }
        UploadFloatPixels(clean,background);
    }
    std::vector<unsigned char> ReadPixels(){
        std::vector<unsigned char> pixels(64*64*4);
        pl_tex_transfer_params read{};read.tex=target;read.ptr=pixels.data();
        Assert::IsTrue(pl_tex_download(device->gpu,&read));
        return pixels;
    }
    std::array<int,3> Read(int x,int y){
        std::vector<unsigned char> pixels(64*64*4);pl_tex_transfer_params read{};read.tex=target;read.ptr=pixels.data();
        Assert::IsTrue(pl_tex_download(device->gpu,&read));const size_t o=(y*64+x)*4;
        return {pixels[o],pixels[o+1],pixels[o+2]};
    }
    static std::wstring PixelText(const std::array<int,3>& p){
        return L"R="+std::to_wstring(p[0])+L" G="+std::to_wstring(p[1])+L" B="+std::to_wstring(p[2]);
    }
    std::array<int,3> Draw(){
        auto params=pl_render_default_params;params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
        Assert::IsTrue(temporal.Render(renderer,input,output,params),L"Motion render failed");
        std::vector<unsigned char> pixels(64*64*4);pl_tex_transfer_params read{};read.tex=target;read.ptr=pixels.data();
        Assert::IsTrue(pl_tex_download(device->gpu,&read));const size_t o=(32*64+32)*4;
        return {pixels[o],pixels[o+1],pixels[o+2]};
    }
};

// Deliberately distinguish the complete old packet from a new raw picture.
// Reusing only its caption would leave the new green source-caption patch.
struct SubtitlePacketHoldFixture {
    GpuFixture g;
    MotionConfig::Settings settings;
    TemporalRenderer::PresentationGeometry geometry{};
    SubtitlePacketHoldFixture() {
        settings.smoothMotion="always";settings.mixer="oversample";settings.deinterlace="off";
        geometry.valid=true;geometry.familyBase={0,0,64,64};geometry.sourceCrop={0,0,64,64};
        geometry.verifiedVisible={0,0,64,64};geometry.viewportEpoch=7;
        geometry.owner=1;geometry.visibleSafe=true;geometry.cleaned=true;
    }
    void Capture(uint64_t sequence,bool cue,bool oldScene,int glyphColor=1,
        uint64_t generation=1,bool discontinuity=false,double sourceHz=24,
        bool confirmedNoCue=false,double displayHz=60) {
        std::vector<float> picture(64*64*4),layer(64*64*4);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
            const size_t o=(y*64+x)*4;
            picture[o]=picture[o+1]=picture[o+2]=oldScene?1.0f:0.0f;
            picture[o+3]=1.0f;
            if(x>=8&&x<16&&y>=40&&y<48) {
                picture[o]=picture[o+2]=0.0f;picture[o+1]=oldScene?0.0f:1.0f;
            }
            if(cue&&x>=24&&x<40&&y>=24&&y<40) {
                layer[o+(glyphColor==1?0:2)]=1.0f;layer[o+3]=1.0f;
            }
        }
        g.Upload(0);g.UploadFloatPixels(g.clean,picture);g.UploadFloatPixels(g.layer,layer);
        g.temporal.Begin(settings,sourceHz,displayHz,false,0,generation,sequence,
            double(sequence-1)/sourceHz,discontinuity,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,cue?g.layer:nullptr,
            sequence,{24,24,40,40}));
        if(g.temporal.Active()) {
            auto current=geometry;current.cleaned=cue||confirmedNoCue;
            Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,current));
        }
        g.temporal.outputPts=double(sequence-1)/sourceHz;
    }
    void Seed() {
        Capture(1,true,true);
        Assert::IsFalse(Select(11,7));
        Render(11);AssertOldPixels();
        Assert::AreEqual(uint64_t(1),g.temporal.LastSubtitleSequence());
    }
    static pl_render_params Parameters() {
        auto params=pl_render_default_params;params.dither_params=nullptr;
        params.deband_params=nullptr;params.peak_detect_params=nullptr;return params;
    }
    bool Select(uint64_t processingEpoch=11,uint64_t viewportEpoch=7) {
        const auto params=Parameters();
        return g.temporal.SelectSubtitleFallback(processingEpoch,viewportEpoch,g.input,g.output,params,
            g.target->params.w,g.target->params.h);
    }
    void Render(uint64_t processingEpoch) {
        auto params=Parameters();
        Assert::IsTrue(g.temporal.Render(g.renderer,g.input,g.output,params,processingEpoch));
        g.temporal.MarkSubmitted();
    }
    void AssertOldPixels() {
        const auto glyph=g.Read(32,32),picture=g.Read(4,4),cleanup=g.Read(12,44);
        Assert::IsTrue(glyph[0]>230&&glyph[1]<20&&glyph[2]<20,L"Seed source lost its red glyph");
        for(int c=0;c<3;++c)Assert::IsTrue(picture[c]>230,L"Seed picture pixels were not preserved");
        for(int c=0;c<3;++c)Assert::IsTrue(cleanup[c]<20,L"Seed source lost its own cleanup");
    }
    void AssertNewPixels(bool cue=false) {
        const auto glyph=g.Read(32,32),picture=g.Read(4,4),rawCaption=g.Read(12,44);
        for(int c=0;c<3;++c)Assert::IsTrue(picture[c]<20,L"Expired packet retained the old movie picture");
        if(cue)Assert::IsTrue(glyph[2]>230&&glyph[0]<20&&glyph[1]<20,L"New blue cue did not replace the held red cue");
        else for(int c=0;c<3;++c)Assert::IsTrue(glyph[c]<20,L"Expired hold retained an old subtitle");
        Assert::IsTrue(rawCaption[1]>230&&rawCaption[0]<20&&rawCaption[2]<20,
            L"Current picture was erased using old cleanup");
    }
};
}
TEST_CLASS(MotionRendererTests){public:
    TEST_METHOD(WrappedHistoryViewsRequireActualFormatSupport) {
        pl_fmt_t format{};
        pl_tex_t plane{};
        plane.params.format=&format;
        plane.params.blit_src=plane.params.sampleable=plane.params.storable=true;
        format.caps=PL_FMT_CAP_SAMPLEABLE;
        Assert::IsFalse(TemporalRenderer::CanRetainStagedPlane(&plane));
        format.caps=static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_BLITTABLE);
        Assert::IsFalse(TemporalRenderer::CanRetainStagedPlane(&plane));
        plane.params.storable=false;
        Assert::IsTrue(TemporalRenderer::CanRetainStagedPlane(&plane));
        plane.params.storable=true;
        format.caps=static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE|PL_FMT_CAP_BLITTABLE|PL_FMT_CAP_STORABLE);
        Assert::IsTrue(TemporalRenderer::CanRetainStagedPlane(&plane));
        plane.params.blit_src=false;
        Assert::IsFalse(TemporalRenderer::CanRetainStagedPlane(&plane));
        Assert::IsFalse(TemporalRenderer::CanRetainStagedPlane(nullptr));
    }
    TEST_METHOD(PrecompiledProgramsTakePriorityWithoutEvictingLocalVariants) {
        VpShaderCache::StartupObjects snapshot;
        pl_cache_params params{};
        params.priv=&snapshot;
        params.get=[](void* self,uint64_t key) {
            return static_cast<VpShaderCache::StartupObjects*>(self)->Lookup(key);
        };
        struct Cache {
            pl_cache value;
            ~Cache() { pl_cache_destroy(&value); }
        } local{pl_cache_create(&params)}, bundle{pl_cache_create(nullptr)};
        const auto put=[](pl_cache cache,uint64_t key,int value) {
            pl_cache_obj obj{key,&value,sizeof(value),nullptr};
            pl_cache_set(cache,&obj);
        };
        put(local.value,11,1);
        put(local.value,12,2);
        Assert::IsFalse(snapshot.InstallPrograms(local.value,bundle.value));
        Assert::AreEqual(2,pl_cache_objects(local.value));
        put(bundle.value,11,3);
        put(bundle.value,13,4);
        Assert::IsTrue(snapshot.InstallPrograms(local.value,bundle.value));
        pl_cache_destroy(&bundle.value);
        snapshot.Include(local.value);
        Assert::AreEqual(size_t(3),snapshot.Size());
        pl_cache_obj first{11},second{11},old{12},added{13},unknown{14};
        Assert::IsTrue(pl_cache_get(local.value,&first));
        Assert::IsTrue(pl_cache_get(local.value,&second)); // concurrent checkout
        Assert::IsTrue(pl_cache_get(local.value,&old));
        Assert::IsTrue(pl_cache_get(local.value,&added));
        Assert::IsFalse(pl_cache_get(local.value,&unknown));
        const auto check=[](pl_cache_obj& obj,int expected) {
            Assert::AreEqual(sizeof(expected),obj.size);
            Assert::IsTrue(std::memcmp(obj.data,&expected,sizeof(expected))==0);
            pl_cache_obj_free(&obj);
        };
        check(first,3); check(second,3); check(old,2); check(added,4);
        Assert::AreEqual(3u,snapshot.ProgramHits());
    }
    TEST_METHOD(PackedRgbGpuUploadRetainsSuccessiveFramesWithExactChannelCodes) {
        GpuFixture g;
        struct Dispatch {
            pl_dispatch value = nullptr;
            ~Dispatch() { pl_dispatch_destroy(&value); }
        } dispatch;
        MotionConfig::Settings settings;
        settings.smoothMotion = "always";
        settings.mixer = "linear";
        settings.deinterlace = "off";
        int sequence = 0;
        for (auto encoding : { VideoFrameEncoding::R10l, VideoFrameEncoding::R10b }) {
            AlphaNativeRgbLayout layout;
            Assert::IsTrue(GetAlphaNativeRgbLayout(encoding, layout));
            Assert::IsTrue(AlphaNativeRgbLowPadBits(layout) > 0);
            for (int frame = 0; frame < 2; ++frame) {
                ++sequence;
                const int width = 63, height = 8, stride = 64;
                std::vector<uint32_t> words(stride * height, 0);
                std::vector<uint32_t> expected(width * height);
                for (int y = 0; y < height; ++y) {
                    for (int x = 0; x < width; ++x) {
                        unsigned r = (x * 31 + sequence) % 1024;
                        unsigned b = (y * 137 + x) % 1024;
                        unsigned green = 1023 - r;
                        unsigned word = (r << 22) | (green << 12) | (b << 2) | 3;
                        words[y * stride + x] = encoding == VideoFrameEncoding::R10b
                            ? _byteswap_ulong(word) : word;
                        expected[y * width + x] = r | (green << 10) | (b << 20) | 0xC0000000u;
                    }
                }
                pl_plane_data plane{};
                plane.type = PL_FMT_UNORM;
                plane.width = width;
                plane.height = height;
                plane.row_stride = stride * sizeof(uint32_t);
                plane.pixel_stride = sizeof(uint32_t);
                plane.pixels = words.data();
                auto input = g.input;
                input.crop = {0, 0, float(width), float(height)};
                Assert::IsTrue(UploadLowPadNativeRgb(g.device->gpu, nullptr, dispatch.value,
                    g.luma, g.chroma, plane, layout, input.planes[0]));
                g.temporal.Begin(settings, 24, 60, false, 0, 1, sequence, (sequence - 1) / 24.0, false);
                bool retained = false;
                Assert::IsTrue(g.temporal.Capture(g.device->gpu, input, sequence, nullptr, {}, &retained));
                Assert::IsTrue(retained);
                pl_tex_params readable = g.chroma->params;
                readable.blit_dst = true;
                readable.host_readable = true;
                Assert::IsTrue(pl_tex_recreate(g.device->gpu, &g.clean, &readable));
                pl_tex_blit_params copy{};
                copy.src = g.chroma;
                copy.dst = g.clean;
                pl_tex_blit(g.device->gpu, &copy);
                const bool wide = readable.format->texel_size == 8;
                std::vector<uint32_t> actual(expected.size());
                std::vector<uint16_t> rgba16(wide ? expected.size() * 4 : 0);
                pl_tex_transfer_params read{};
                read.tex = g.clean;
                read.ptr = wide ? static_cast<void*>(rgba16.data()) : actual.data();
                Assert::IsTrue(pl_tex_download(g.device->gpu, &read));
                if (wide) {
                    for (size_t i = 0; i < actual.size(); ++i) {
                        auto code = [&](size_t channel) {
                            return (rgba16[i * 4 + channel] * 1023u + 32767u) / 65535u;
                        };
                        Assert::AreEqual(uint16_t(65535), rgba16[i * 4 + 3]);
                        actual[i] = code(0) | (code(1) << 10) | (code(2) << 20) | 0xC0000000u;
                    }
                }
                Assert::IsTrue(actual == expected);
            }
        }
    }

    TEST_METHOD(SubtitlePreparationBootstrapCompilesWithExplicitMovieDomain) {
        GpuFixture g;
        auto params=pl_render_fast_params;params.deinterlace_params=nullptr;
        SubtitleGeneratedGrayStyle style;style.blurPixels=4;
        SubtitlePipelinePreparationRequest request(g.input,params,true,style,3);
        CComPtr<IDXGIDevice> dxgi;CComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC description{};
        Assert::IsTrue(SUCCEEDED(g.device->device->QueryInterface(IID_PPV_ARGS(&dxgi))));
        Assert::IsTrue(SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetDesc(&description)));
        request.adapter=description.AdapterLuid;request.featureLevel=g.device->device->GetFeatureLevel();
        Assert::IsTrue(request.Compile(nullptr),
            L"production startup Compile must warm composition, cleanup and layer shaders with explicit synthetic movie authority");
    }
    TEST_METHOD(SubtitlePreparationWarmsCompletePacketMix) {
        GpuFixture g;
        struct Cache { pl_cache value=pl_cache_create(nullptr); ~Cache(){pl_cache_destroy(&value);} } cache;
        auto params=pl_render_high_quality_params;
        for (auto preset=pl_frame_mixers; preset->name; ++preset) {
            if (std::string(preset->name)=="linear") {
                params.frame_mixer=preset->filter;
                break;
            }
        }
        Assert::IsNotNull(params.frame_mixer);
        auto destination=g.output;
        destination.crop={4,8,60,56};
        SubtitlePipelinePreparationRequest request(g.input,params,true,{},3);
        CComPtr<IDXGIDevice> dxgi;
        CComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC description{};
        Assert::IsTrue(SUCCEEDED(g.device->device->QueryInterface(IID_PPV_ARGS(&dxgi))));
        Assert::IsTrue(SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetDesc(&description)));
        request.adapter=description.AdapterLuid;
        request.featureLevel=g.device->device->GetFeatureLevel();
        request.mixDuration=0.4f;
        Assert::IsTrue(request.CompilePresentation(cache.value,g.cleanInput,destination));

        const auto before=pl_cache_signature(cache.value);
        pl_gpu_set_cache(g.device->gpu,cache.value);
        const pl_frame* frames[]{&g.cleanInput,&g.cleanInput};
        const uint64_t signatures[]{101,102};
        using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
        const Timestamp timestamps[]{-0.75,0.25};
        pl_frame_mix mix{};
        mix.num_frames=2; mix.frames=frames; mix.signatures=signatures;
        mix.timestamps=timestamps; mix.vsync_duration=0.4f;
        params.deband_params=nullptr;
        params.deinterlace_params=nullptr;
        const bool rendered=pl_render_image_mix(g.renderer,&mix,&destination,&params);
        pl_gpu_finish(g.device->gpu);
        const auto after=pl_cache_signature(cache.value);
        pl_gpu_set_cache(g.device->gpu,nullptr);
        Assert::IsTrue(rendered);
        Assert::IsTrue(before==after,L"Complete-packet presentation compiled an unprepared shader");
    }
    TEST_METHOD(SubtitlePreparationReusesCacheAcrossCueGeometryAndAllCompositionPhases) {
        for (int scenario : {0, 1, 2}) {
            GpuFixture g;
            struct Cache { pl_cache value=pl_cache_create(nullptr); ~Cache(){pl_cache_destroy(&value);} } cache;
            pl_gpu_set_cache(g.device->gpu,cache.value);
            g.Upload(100);
            if (scenario==2) g.CreateP010AlternatingChroma();
            auto source=scenario==2?g.p010Input:g.input;
            auto params=pl_render_high_quality_params;
            pl_deinterlace_params deinterlace{};deinterlace.algo=PL_DEINTERLACE_YADIF;
            if(scenario==2) {
                source.field=source.first_field=PL_FIELD_TOP;
                params.deinterlace_params=&deinterlace;
            } else params.deinterlace_params=nullptr;
            // This case renders each processed source below with pl_render_image.
            // Match its no-mixer contract during preparation; the complete-packet
            // mix contract has its own cache-signature test above.
            params.frame_mixer=nullptr;
            const bool temporal=scenario!=0;
            SubtitleGeneratedGrayStyle style;
            auto request=std::make_shared<SubtitlePipelinePreparationRequest>(source,params,temporal,style,3,&g.output);
            CComPtr<IDXGIDevice> dxgi;CComPtr<IDXGIAdapter> adapter;DXGI_ADAPTER_DESC description{};
            Assert::IsTrue(SUCCEEDED(g.device->device->QueryInterface(IID_PPV_ARGS(&dxgi))));
            Assert::IsTrue(SUCCEEDED(dxgi->GetAdapter(&adapter))&&SUCCEEDED(adapter->GetDesc(&description)));
            request->adapter=description.AdapterLuid;request->featureLevel=g.device->device->GetFeatureLevel();
            NlsPipelinePreparation worker;
            Assert::IsTrue(worker.Submit("subtitles", [request, &cache](NlsPipelinePreparation::Compiler& compiler) {
                return request->Compile(cache.value, compiler) && compiler.creates == 1;
            }));
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(300);
            while(worker.Get("subtitles")==NlsPipelinePreparation::Status::Pending && std::chrono::steady_clock::now()<deadline) {
                // The live GPU remains available while the independent worker
                // builds subtitle programs. Draw real changing video throughout.
                g.Upload(100);
                Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&pl_render_fast_params));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            Assert::IsTrue(worker.Get("subtitles")==NlsPipelinePreparation::Status::Ready);
            worker.Stop();
            const auto before=pl_cache_signature(cache.value);
            const auto* hook=CreateSubtitleCutPasteHook(g.device->gpu);
            Assert::IsNotNull(hook);
            const auto processing=CaptureSubtitleSourceProcessingOptions(params);
            pl_frame neighbor=source;source.prev=source.next=scenario==2?&neighbor:nullptr;
            for(int fill:{0,1,2,3})for(int shift:{0,3,7})for(int background:{3,5})for(float radius:{0.0f,3.0f,8.0f}) {
                SubtitleCutPasteGeometry geometry{};geometry.valid=true;geometry.glyphScale=1.0f;
                geometry.pictureTop=16;geometry.pictureBottom=48;
                geometry.source={8+shift,54,55,61};geometry.destination={8+shift,36,55,43};
                geometry.content=geometry.destination;geometry.pictureCapture=geometry.destination;
                geometry.generatedCleanup=geometry.source;geometry.glyphLines[0]=geometry.source;
                // Match the independently declared full-raster bootstrap movie.
                geometry.acceptedMovie={0,0,64,64};
                geometry.donorExclusion=geometry.generatedCleanup;geometry.donorFromTop=false;
                style.blurPixels=radius;
                style.opacity=shift==0?0.0f:0.75f;
                style.maxLuminance=shift==0?1.0f:0.25f;
                style.textColor[2]=shift==0?0.0f:1.0f;
                style.borderWidth=shift==0?0.0f:4.0f;
                style.borderOpacity=shift==0?0.0f:1.0f;
                geometry.roundedCorners=shift!=0;
                geometry.extendToBar=shift!=0;
                for(auto phase:{SubtitleCompositionPhase::All,SubtitleCompositionPhase::CleanupOnly,SubtitleCompositionPhase::LayerOnly}) {
                    auto input=source;
                    const bool layer=phase==SubtitleCompositionPhase::LayerOnly;
                    if(layer){input.field=input.first_field=PL_FIELD_NONE;input.prev=input.next=nullptr;}
                    Assert::IsTrue(BindSubtitleCutPasteHook(hook,geometry,background,input.color.transfer,style,fill,phase));
                    pl_frame composed{};
                    Assert::IsTrue(RenderSubtitleFullRaster(g.preparation,g.device->gpu,input,hook,
                        layer?&g.layer:&g.clean,composed,layer||temporal,!layer&&background==5,layer,
                        !layer&&scenario==2?&deinterlace:nullptr,temporal?&processing:nullptr));
                }
            }
            Logger::WriteMessage(("Subtitle cache scenario="+std::to_string(scenario)+
                " hooks_reused="+std::to_string(before==pl_cache_signature(cache.value))+"\n").c_str());
            Assert::IsTrue(before==pl_cache_signature(cache.value),L"Subtitle hook phases added a cache entry before final presentation");
            // Exercise the newly activated RGB-to-output path as well as the hooks.
            auto normalized=g.cleanInput; normalized.color=source.color; normalized.planes[0].texture=g.clean;
            auto destination=g.output;
            auto finalParams=params;
            finalParams.deinterlace_params=nullptr; finalParams.frame_mixer=nullptr;
            if(temporal) {
                destination.planes[0].texture=g.layer;
                destination.repr=pl_color_repr_rgb; destination.repr.levels=PL_COLOR_LEVELS_FULL;
                destination.repr.alpha=PL_ALPHA_NONE;
                finalParams.deband_params=nullptr; finalParams.dither_params=nullptr;
                finalParams.error_diffusion=nullptr; finalParams.blend_params=nullptr;
            }
            Assert::IsTrue(pl_render_image(g.renderer,&normalized,&destination,&finalParams));
            pl_gpu_finish(g.device->gpu);
            const auto after=pl_cache_signature(cache.value);
            pl_mpv_user_shader_destroy(&hook);
            pl_gpu_set_cache(g.device->gpu,nullptr);
            Assert::IsTrue(before==after,L"Live subtitle geometry/phase created an unprepared shader");
        }
    }
    TEST_METHOD(NlsPreparationUsesActualCompositionContract) {
        GpuFixture g;
        MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        auto params=pl_render_default_params;
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::AreEqual(0,g.temporal.NlsPreparationInput(g.input,params).num_planes,
            L"First composition frame must defer NLS preparation");
        for(uint64_t i=0;i<4;++i) {
            g.UploadComposition(false,0);
            g.temporal.Begin(settings,24,60,false,0,1,i+1,double(i)/24,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,i+1));
        }
        g.temporal.outputPts=1.0/24;
        g.Draw();
        auto raw=g.input;
        raw.icc=reinterpret_cast<pl_icc_object>(uintptr_t(1));
        raw.film_grain.type=PL_FILM_GRAIN_H274;
        raw.acquire=[](pl_gpu,pl_frame*){return true;};
        const auto actual=g.temporal.NlsPreparationInput(raw,params);
        Assert::AreEqual(1,actual.num_planes);
        Assert::IsTrue(!actual.icc&&!actual.acquire&&!actual.lut);
        Assert::IsTrue(actual.film_grain.type==PL_FILM_GRAIN_NONE);
        Assert::IsTrue(actual.color.transfer==g.cleanInput.color.transfer);
        Assert::IsTrue(actual.planes[0].texture->params.w==g.cleanInput.planes[0].texture->params.w);
        Assert::IsTrue(!params.deband_params&&!params.frame_mixer&&!params.deinterlace_params);
        NlsPipelinePreparation::Frame snapshot;
        snapshot.Copy(actual); // Must not reject the consumed raw metadata.
    }
    TEST_METHOD(NlsPreparationUsesPreparedFieldBehindUnpreparedLookahead) {
        GpuFixture g;
        MotionConfig::Settings settings;
        settings.smoothMotion="off"; settings.deinterlace="force";
        settings.algorithm="bob"; settings.fieldOrder="top";
        for(uint64_t sequence=1;sequence<=3;++sequence) {
            g.UploadComposition(false,0);
            g.temporal.Begin(settings,30,60,true,1,1,sequence,double(sequence-1)/30,false,true);
            Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,sequence,
                [&](const pl_frame&,const pl_deinterlace_params&,pl_frame& clean,pl_tex& layer,pl_rect2d& bounds) {
                    clean=g.cleanInput;layer=nullptr;bounds={};return true;
                }));
        }
        g.temporal.outputPts=0;
        Assert::IsTrue(g.temporal.PreflightCompositionOutput());
        auto params=pl_render_high_quality_params;
        const auto prepared=g.temporal.NlsPreparationInput(g.input,params);
        Assert::AreEqual(1,prepared.num_planes);
        Assert::IsTrue(prepared.repr.sys==PL_COLOR_SYSTEM_RGB);
        Assert::IsTrue(prepared.color.transfer==g.cleanInput.color.transfer);
        Assert::IsTrue(!params.deinterlace_params&&!params.frame_mixer&&!params.deband_params);
    }
    TEST_METHOD(NlsPreparationTenSecondGateKeepsLiveFramesRendering) {
        GpuFixture g;
        NlsPipelinePreparation worker;
        struct Gate { std::promise<void> release; ~Gate(){try{release.set_value();}catch(...){}} } gate;
        auto released = gate.release.get_future().share();
        auto entered = std::make_shared<std::promise<void>>();
        auto started = entered->get_future();
        g.Upload(90); g.Draw();
        Assert::IsTrue(worker.Submit("nls", [entered,released] { entered->set_value(); released.wait(); return true; }));
        Assert::IsTrue(started.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        int rendered = 0;
        while (std::chrono::steady_clock::now() < end) {
            g.Upload((rendered & 1) ? 80 : 120);
            const auto pixel = g.Draw();
            Assert::IsTrue(pixel[0] > 40, L"Fallback output went black during preparation");
            Assert::IsTrue(worker.Get("nls") == NlsPipelinePreparation::Status::Pending);
            ++rendered;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        Assert::IsTrue(rendered > 30, L"Presentation did not progress during the compiler gate");
        gate.release.set_value();
        worker.Stop();
    }
    TEST_METHOD(NlsPreparationOnlyNewestRequestCanActivate) {
        NlsPipelinePreparation worker;
        struct Gate { std::promise<void> release; ~Gate(){try{release.set_value();}catch(...){}} } gate;
        auto released = gate.release.get_future().share();
        auto entered = std::make_shared<std::promise<void>>();
        auto started = entered->get_future();
        auto executed = std::make_shared<std::atomic<int>>(0);
        Assert::IsTrue(worker.Submit("old", [entered,released,executed] { entered->set_value(); released.wait(); ++*executed; return true; }));
        Assert::IsTrue(started.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
        for (int i = 0; i < 100; ++i)
            Assert::IsTrue(worker.Submit(std::to_string(i), [executed] { ++*executed; return true; }));
        gate.release.set_value();
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (worker.Get("99") != NlsPipelinePreparation::Status::Ready && std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
        Assert::IsTrue(worker.Get("99") == NlsPipelinePreparation::Status::Ready);
        Assert::IsTrue(worker.Get("old") == NlsPipelinePreparation::Status::Missing);
        Assert::AreEqual(2, executed->load(), L"More than one active and newest pending job executed");
        worker.Invalidate();
        Assert::IsTrue(worker.Get("99") == NlsPipelinePreparation::Status::Missing);
    }
    TEST_METHOD(NlsPreparedProfilesSurviveOffAndOtherSelections) {
        using Status = NlsPipelinePreparation::Status;
        std::atomic<int> compilations{0};
        NlsPipelinePreparation worker;
        // Exercise the handoff back to the waiting worker many times. The
        // production mailbox intentionally declines admission on contention.
        // Retry only admission, under the same deadline as completion. A
        // failed or superseded job must still fail this test.
        for (int cycle = 0; cycle < 64; ++cycle) {
            for (const auto* key : {"standard", "plus"}) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (!worker.Submit(key, [&] { ++compilations; return true; })) {
                    Assert::IsTrue(std::chrono::steady_clock::now() < deadline);
                    std::this_thread::yield();
                }
                while (worker.Get(key) == Status::Pending &&
                    std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                Assert::IsTrue(worker.Get(key) == Status::Ready);
                worker.Invalidate(false); // Off, followed by another selection.
            }
            for (int toggle = 0; toggle < 20; ++toggle) {
                worker.Invalidate(false);
                Assert::IsTrue(worker.Get(toggle % 2 ? "plus" : "standard") == Status::Ready);
            }
            Assert::AreEqual(2 * (cycle + 1), compilations.load());
            Assert::IsTrue(worker.Get("changed-shader-or-source") == Status::Missing);
            worker.Invalidate();
            Assert::IsTrue(worker.Get("plus") == Status::Missing);
            Assert::IsTrue(worker.Get("standard") == Status::Missing);
        }
    }
    TEST_METHOD(NlsPreparationRetainsAllExactProfilesUntilDeviceReset) {
        using Status = NlsPipelinePreparation::Status;
        std::atomic<int> attempts{0};
        NlsPipelinePreparation worker;
        for (int i = 0; i < 128; ++i) {
            const auto key = "processing|graph|" + std::to_string(i);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!worker.Submit(key, [&] { ++attempts; return true; }) &&
                std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
            while (worker.Get(key) == Status::Pending && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            Assert::IsTrue(worker.Get(key) == Status::Ready);
            worker.Invalidate(false);
        }
        for (int i = 0; i < 128; ++i) {
            const auto key = "processing|graph|" + std::to_string(i);
            Assert::IsTrue(worker.Get(key) == Status::Ready);
            Assert::IsTrue(worker.Get(key + "|another-output") == Status::Missing);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!worker.Submit(key, [&] { ++attempts; return false; }))
                Assert::IsTrue(std::chrono::steady_clock::now() < deadline);
            Assert::IsTrue(worker.Get(key) == Status::Ready);
        }
        Assert::AreEqual(128, attempts.load());
        worker.Invalidate();
        for (int i = 0; i < 128; ++i)
            Assert::IsTrue(worker.Get("processing|graph|" + std::to_string(i)) == Status::Missing);
    }
    TEST_METHOD(NlsPreparationReusesOnlyCompatibleWorkerDevices) {
        using Prep = NlsPipelinePreparation;
        GpuFixture g;
        CComPtr<IDXGIDevice> dxgi;
        CComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC description{};
        Assert::IsTrue(SUCCEEDED(g.device->device->QueryInterface(IID_PPV_ARGS(&dxgi))));
        Assert::IsTrue(SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&description)));
        const int level = g.device->device->GetFeatureLevel();
        const auto luid = description.AdapterLuid;
        const auto liveGpu = g.device->gpu;
        struct Cache { pl_cache value=pl_cache_create(nullptr); ~Cache(){pl_cache_destroy(&value);} } first, second;
        Assert::IsTrue(first.value && second.value);
        Prep worker;
        const auto prepare = [&](const char* key, pl_cache cache, bool noCompute, bool reuse) {
            const auto job = [=](Prep::Compiler& compiler) {
                auto gpu = compiler.Acquire(cache, luid, level, noCompute);
                return gpu && gpu != liveGpu && compiler.creates == (reuse ? 0u : 1u) &&
                    compiler.reuses == (reuse ? 1u : 0u);
            };
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!worker.Submit(key, job) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            while (worker.Get(key) == Prep::Status::Pending && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            Assert::IsTrue(worker.Get(key) == Prep::Status::Ready);
        };
        prepare("one", first.value, false, false);
        worker.Invalidate(false);
        prepare("two", first.value, false, true);
        prepare("three", second.value, false, false);
        prepare("four", second.value, true, false);
        worker.Invalidate();
        prepare("four", second.value, true, false);
        worker.Stop();
    }
    TEST_METHOD(SubtitlePreparationOwnsPresentationOptions) {
        GpuFixture g;
        auto params=pl_render_fast_params;
        pl_custom_lut lut{};
        float data[] = { 0.25f, 0.5f, 0.75f };
        lut.data = data;
        lut.size[0] = 1;
        pl_blend_params blend{};
        pl_error_diffusion_kernel diffusion{};
        char name[] = "original";
        diffusion.name = name;
        diffusion.description = name;
        diffusion.divisor = 1;
        params.lut = &lut;
        params.blend_params = &blend;
        params.error_diffusion = &diffusion;
        SubtitlePipelinePreparationRequest request(g.input, params, true, {}, 3, &g.output);
        data[0] = 1.0f;
        name[0] = 'X';
        Assert::IsTrue(request.options->params.lut == &request.lut.value);
        Assert::IsTrue(request.options->params.lut->data[0] == 0.25f);
        Assert::IsTrue(request.options->params.blend_params == &request.blend);
        Assert::IsTrue(request.options->params.error_diffusion == &request.diffusion);
        Assert::IsTrue(std::string(request.diffusion.name) == "original");
        Assert::IsTrue(std::string(request.diffusion.description) == "original");
    }
    TEST_METHOD(NlsSelectionCancellationNeverRemembersSupersededCompletion) {
        NlsPipelinePreparation worker;
        struct Gate { std::promise<void> release; ~Gate(){try{release.set_value();}catch(...){}} } gate;
        auto released = gate.release.get_future().share();
        std::promise<void> entered;
        auto started = entered.get_future();
        Assert::IsTrue(worker.Submit("old", [&entered,released] { entered.set_value(); released.wait(); return true; }));
        Assert::IsTrue(started.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
        worker.Invalidate(false);
        Assert::IsTrue(worker.Submit("new", [] { return true; }));
        gate.release.set_value();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (worker.Get("new") == NlsPipelinePreparation::Status::Pending &&
            std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        Assert::IsTrue(worker.Get("new") == NlsPipelinePreparation::Status::Ready);
        Assert::IsTrue(worker.Get("old") == NlsPipelinePreparation::Status::Missing);
    }
    TEST_METHOD(NlsPreparationFailureRemainsFailedAndCanRetry) {
        NlsPipelinePreparation worker;
        Assert::IsTrue(worker.Submit("bad", []()->bool {throw std::runtime_error("compile");}));
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while(worker.Get("bad") == NlsPipelinePreparation::Status::Pending && std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
        Assert::IsTrue(worker.Get("bad") == NlsPipelinePreparation::Status::Failed);
        worker.Invalidate();
        while (!worker.Submit("bad", [] {return true;})) {
            Assert::IsTrue(std::chrono::steady_clock::now() < end);
            std::this_thread::yield();
        }
        while(worker.Get("bad") == NlsPipelinePreparation::Status::Pending && std::chrono::steady_clock::now() < end)
            std::this_thread::yield();
        Assert::IsTrue(worker.Get("bad") == NlsPipelinePreparation::Status::Ready);
    }
    TEST_METHOD(NlsPreparationCacheReusedAcrossIsolatedDevices) {
        for (const char* name : {"NLS.glsl", "NLSPlus.glsl"}) {
            std::string path = __FILE__;
            for (int i = 0; i < 3; ++i) path.resize(path.find_last_of("\\/"));
            std::ifstream file(path + "\\shaders\\" + name);
            std::string shader((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            Assert::IsFalse(shader.empty());
            for (const auto& item : std::vector<std::pair<std::string,std::string>>{
                {"strength","1.0"},{"curve","2.0"},{"geometry","1"},{"center_protection","0.35"},
                {"axis_balance","0.5"},{"max_center_zoom","1.08"},
                {"horizontal_center_protection","0.35"},{"vertical_center_protection","0.25"}}) {
                const auto token = "{{" + item.first + "}}";
                for (auto pos = shader.find(token); pos != std::string::npos; pos = shader.find(token))
                    shader.replace(pos, token.size(), item.second);
            }
            for (bool hdr : {false, true}) for (bool processed : {false,true}) {
                GpuFixture g;
                struct Cache {pl_cache value=pl_cache_create(nullptr);~Cache(){pl_cache_destroy(&value);}} cache;
                pl_gpu_set_cache(g.device->gpu, cache.value);
                auto params = pl_render_high_quality_params;
                params.dynamic_constants = true;
                params.peak_detect_params = nullptr;
                if (hdr) {
                    g.input.color.transfer=PL_COLOR_TRC_PQ;g.input.color.primaries=PL_COLOR_PRIM_BT_2020;g.input.color.hdr.max_luma=1000;
                    params.frame_mixer=&pl_filter_bicubic; // Wider than the original two-frame prewarm.
                    Assert::IsTrue(pl_frame_mix_radius(&params)>0.75f);
                }
                g.Upload(100);
                Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&params),L"Ordinary-fit baseline failed");
                auto request = std::make_shared<NlsPipelinePreparation::Request>(g.input,g.output,params,shader);
                CComPtr<IDXGIDevice> dxgi; CComPtr<IDXGIAdapter> adapter; DXGI_ADAPTER_DESC description{};
                Assert::IsTrue(SUCCEEDED(g.device->device->QueryInterface(IID_PPV_ARGS(&dxgi))));
                Assert::IsTrue(SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&description)));
                request->adapter=description.AdapterLuid;request->featureLevel=g.device->device->GetFeatureLevel();
                request->stretch=1.25f; request->processedSource=processed;
                NlsPipelinePreparation worker;
                Assert::IsTrue(worker.Submit("gpu", [request, &cache](NlsPipelinePreparation::Compiler& compiler) {
                    return request->Compile(cache.value, compiler) && compiler.creates == 1;
                }));
                const auto end = std::chrono::steady_clock::now()+std::chrono::seconds(60);
                while(worker.Get("gpu")==NlsPipelinePreparation::Status::Pending && std::chrono::steady_clock::now()<end)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                Assert::IsTrue(worker.Get("gpu")==NlsPipelinePreparation::Status::Ready,L"Isolated NLS compilation failed");
                worker.Stop();
                const auto before=pl_cache_signature(cache.value);
                const pl_hook* hook=pl_mpv_user_shader_parse(g.device->gpu,shader.data(),shader.size());
                Assert::IsNotNull(hook);
                for(int i=0;i<hook->num_parameters;++i)
                    if(std::string(hook->parameters[i].name)=="stretch_ratio")hook->parameters[i].data->f=1.25f;
                params.hooks=&hook;params.num_hooks=1;
                if(processed) {
                    g.output.planes[0].texture=g.clean;
                    g.output.repr=pl_color_repr_rgb; g.output.repr.levels=PL_COLOR_LEVELS_FULL;
                    g.output.repr.alpha=PL_ALPHA_NONE;
                    params.dither_params=nullptr; params.error_diffusion=nullptr;
                    params.blend_params=nullptr; params.frame_mixer=nullptr;
                }
                g.Upload(100);
                Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&params));
                if (hdr && !processed) {
                    using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
                    const pl_frame* frames[8]{};uint64_t signatures[8]{};Timestamp timestamps[8]{};
                    for (int count : {1,2,4,8}) {
                        for (int i=0;i<count;++i) {frames[i]=&g.input;signatures[i]=uint64_t(i+1);timestamps[i]=float(i-count/2)+0.25f;}
                        pl_frame_mix mix{};mix.num_frames=count;mix.frames=frames;mix.signatures=signatures;
                        mix.timestamps=timestamps;mix.vsync_duration=0.5f;
                        Assert::IsTrue(pl_render_image_mix(g.renderer,&mix,&g.output,&params));
                    }
                }
                pl_gpu_finish(g.device->gpu);
                const auto after=pl_cache_signature(cache.value);
                pl_mpv_user_shader_destroy(&hook);
                pl_gpu_set_cache(g.device->gpu,nullptr);
                Assert::IsTrue(before==after,L"First live NLS draw generated a missing cache entry");
                Assert::IsTrue(g.Read(32,32)[0]>0,L"Prepared NLS draw returned black");
            }
        }
    }

    TEST_METHOD(DisplayRefreshCacheSurvivesSourceAndBackbufferReuseWithExactPixels) {
        GpuFixture g;
        g.Upload(90);
        auto params=pl_render_default_params;
        Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&params));
        const auto expected=g.ReadPixels();
        DisplayFrameCache cache;
        Assert::IsTrue(cache.Capture(g.device->gpu,g.target));
        g.Upload(220);
        Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&params));
        Assert::IsTrue(expected!=g.ReadPixels());
        for(int repeat=0;repeat<5;++repeat) {
            Assert::IsTrue(cache.CopyTo(g.target));
            Assert::IsTrue(expected==g.ReadPixels(),L"Repeated output pixels changed");
        }
        Assert::IsFalse(cache.CopyTo(g.clean),L"An incompatible output format must invalidate the repeat");
        cache.Clear();
        Assert::IsFalse(cache.CopyTo(g.target));
    }
    TEST_METHOD(AutoReserveFollowsMatchedBypassFromPrimeThroughLiveChanges) {
        MotionConfig::Settings motion;
        motion.smoothMotion="auto";
        for (const double hz : {24000.0/1001,24.0,25.0,30000.0/1001,50.0,60000.0/1001,60.0}) {
            TemporalRenderer temporal;
            const double display=hz*1.000016;
            const auto eligible=[&](double output) {
                return TemporalRenderer::AllowsSourceReserve(motion,0,hz,output,temporal.Active());
            };
            // The nominal mode is already known before the capture meter publishes.
            Assert::IsTrue(eligible(display));
            temporal.Begin(motion,0,display,false,0,1,1,0,false);
            Assert::IsTrue(eligible(display));
            temporal.Begin(motion,hz,display,false,0,1,2,1/hz,false);
            Assert::IsTrue(eligible(display));
            temporal.Begin(motion,hz,hz*1.5,false,0,1,3,2/hz,false);
            Assert::IsTrue(temporal.Mixing());
            // A matching monitor reading alone cannot override an active mix.
            Assert::IsFalse(eligible(display));
            temporal.Begin(motion,hz,display,false,0,1,4,3/hz,false);
            Assert::IsTrue(eligible(display));
        }
    }
    TEST_METHOD(AutoReserveExcludesUnmatchedBypassAndForcedProcessing) {
        MotionConfig::Settings motion;
        motion.smoothMotion="auto";
        for (const double display : {0.0,24000.0/1001,48.0,60.0,120.0})
            Assert::IsFalse(TemporalRenderer::AllowsSourceReserve(motion,0,24,display,false));
        Assert::IsFalse(TemporalRenderer::AllowsSourceReserve(motion,0,60000.0/1001,60,false));
        motion.smoothMotion="always";
        Assert::IsFalse(TemporalRenderer::AllowsSourceReserve(motion,0,24,24,false));
        motion.smoothMotion="off";
        Assert::IsTrue(TemporalRenderer::AllowsSourceReserve(motion,0,24,24,false));
        motion.smoothMotion="auto";
        motion.deinterlace="force";
        Assert::IsFalse(TemporalRenderer::AllowsSourceReserve(motion,1,24,24,false));
    }
    TEST_METHOD(EveryRefreshDefersToActualMixingIncludingAutoTransitions) {
        MotionConfig::Settings settings;settings.smoothMotion="auto";
        TemporalRenderer temporal;
        const double displays[]={120,24,60,24,0};
        for(size_t i=0;i<5;++i) {
            const bool predicted=TemporalRenderer::WillMix(settings,24,displays[i],false,0);
            temporal.Begin(settings,24,displays[i],false,0,1,i+1,i/24.0,false);
            Assert::AreEqual(predicted,temporal.Mixing());
            Assert::AreEqual(displays[i]==24.0,PresentationConfig::UseRepeatCadence(true,predicted,24,displays[i]));
            Assert::IsFalse(PresentationConfig::UseRepeatCadence(false,predicted,24,displays[i]));
        }
        settings.smoothMotion="off";
        Assert::IsFalse(TemporalRenderer::WillMix(settings,24,60,false,0));
        settings.smoothMotion="always";
        Assert::IsTrue(TemporalRenderer::WillMix(settings,24,120,false,0));
        settings.smoothMotion="auto";
        // Deinterlacing uses a 50 Hz field clock; 100 Hz needs no mixing.
        temporal.Begin(settings,25,100,true,1,2,1,0,false);
        Assert::IsTrue(temporal.Active());Assert::IsFalse(temporal.Mixing());
        Assert::IsFalse(PresentationConfig::UseRepeatCadence(true,temporal.Active(),50,100));
        Assert::AreEqual(temporal.Mixing(),TemporalRenderer::WillMix(settings,25,100,true,1));
    }
    TEST_METHOD(EngagedSmoothMotionOutputIsUnchangedByEveryRefreshPreference) {
        MotionConfig::Settings settings;settings.smoothMotion="auto";
        TemporalRenderer baseline,candidate;
        DisplaySourceClock sourceClock;
        sourceClock.Accept(100,1,24,1,false);
        sourceClock.Accept(100,2,24,1,false); // old synthetic fallback must retire
        for(uint64_t sequence=1;sequence<20;++sequence) {
            const double pts=sequence/24.0;
            const bool mixing=TemporalRenderer::WillMix(settings,24,60,false,0);
            Assert::IsFalse(PresentationConfig::UseRepeatCadence(true,mixing,24,60));
            const double selected=sourceClock.Select(
                PresentationConfig::UseRepeatCadence(true,mixing,24,60),pts,sequence,24,1,false);
            Assert::AreEqual(pts,selected,1e-12);
            Assert::IsFalse(sourceClock.Synthetic());
            baseline.Begin(settings,24,60,false,0,1,sequence,pts,false);
            candidate.Begin(settings,24,60,false,0,1,sequence,selected,false);
            Assert::IsTrue(candidate.Mixing());
            Assert::AreEqual(baseline.outputs.size(),candidate.outputs.size());
            for(size_t i=0;i<baseline.outputs.size();++i)
                Assert::AreEqual(baseline.outputs[i],candidate.outputs[i],1e-12);
        }
        // Auto bypass at an integer multiple keeps the raw source timestamp.
        const bool bypassed=TemporalRenderer::WillMix(settings,24,120,false,0);
        Assert::IsFalse(bypassed);
        Assert::AreEqual(20.0,sourceClock.Select(
            PresentationConfig::UseRepeatCadence(true,bypassed,24,120),20.0,100,24,1,false),1e-12);
        Assert::IsFalse(sourceClock.Synthetic());
    }
    TEST_METHOD(DisplayRefreshUsesNominalDeinterlacingWithoutEnablingBlending) {
        MotionConfig::Settings settings;
        TemporalRenderer temporal;
        temporal.Begin(settings,20.0,360.0,true,1,1,1,0.0,false);
        Assert::IsTrue(temporal.Active());
        Assert::IsFalse(temporal.Mixing());
        Assert::AreEqual(40.0,temporal.ScheduledOutputRateHz(),1e-9);
        Assert::AreEqual(size_t(2),temporal.outputs.size());
        // The display holds each field until the next presentation.
    }
    TEST_METHOD(EveryRefreshPreferenceOnlyAppliesToMatchingRates) {
        using PresentationConfig::UseRepeatCadence;
        const double ntsc = 60000.0 / 1001.0;
        Assert::IsTrue(UseRepeatCadence(true, false, 24, 24));
        Assert::IsTrue(UseRepeatCadence(true, false, ntsc, 59.941));
        Assert::IsFalse(UseRepeatCadence(false, false, ntsc, 59.941));
        Assert::IsFalse(UseRepeatCadence(true, true, ntsc, 59.941));
        for (const double displayHz : {24.0, 50.0, 60.0, 120.0, 0.0})
            Assert::IsFalse(UseRepeatCadence(true, false, ntsc, displayHz));
        Assert::IsFalse(UseRepeatCadence(true, false, 24, 60));
        Assert::IsFalse(UseRepeatCadence(true, false, 24, 120));
        Assert::IsFalse(UseRepeatCadence(true, false, 60, ntsc));
    }
    TEST_METHOD(SmoothMotionOffPreservesSourceCadenceAcrossDifferentDisplayRates) {
        MotionConfig::Settings settings;
        settings.smoothMotion = "off";
        for (const double displayHz : {24.0, 50.0, 60.0, 120.0}) {
            for (const double sourceHz : {24.0, 60.0}) {
                TemporalRenderer renderer;
                for (uint64_t sequence = 1; sequence <= 8; ++sequence) {
                    const double pts = 10.0 + (sequence - 1) / sourceHz;
                    renderer.Begin(settings, sourceHz, displayHz, false, 0, 1, sequence, pts, false);
                    Assert::IsFalse(renderer.Mixing());
                    Assert::AreEqual(size_t(1), renderer.outputs.size());
                    Assert::AreEqual(pts, renderer.outputs.front(), 1e-12);
                }
            }
            TemporalRenderer fields;
            fields.Begin(settings, 30.0, displayHz, true, 1, 1, 1, 0.0, false);
            Assert::IsFalse(fields.Mixing());
            Assert::AreEqual(60.0, fields.ScheduledOutputRateHz(), 1e-9);
            Assert::AreEqual(size_t(2), fields.outputs.size());
        }
    }
    TEST_METHOD(SubtitleAnalysisBudgetIsSharedAcrossTheInputPair) {
        const double hz=60000./1001.;
        for(bool every:{false,true}) {
            const auto c=SubtitleAnalysisCadence(hz,every);
            Assert::AreEqual(every?1u:2u,c.stride);
            Assert::AreEqual(every?1001./60.:1001./30.,c.intervalMs,1e-8);
            Assert::IsTrue(c.FullScan(101) && c.FullScan(103));
            Assert::AreEqual(every,c.FullScan(102));
            for(double low:{23.976,24.,30.}) {
                const auto film=SubtitleAnalysisCadence(low,every);
                Assert::IsTrue(film.stride==1 && film.FullScan(101) && film.FullScan(102));
                Assert::AreEqual(1000./low,film.intervalMs,1e-8);
            }
        }
    }

    TEST_METHOD(AnalysisUsesInputSequenceAndAlternatesOnlyAboveThirty) {
        for(double hz:{23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0,120.0}) {
            unsigned analyses=0;
            for(uint64_t sequence=1;sequence<=120;++sequence) {
                const bool due=InputFrameAnalysisDue(hz,sequence);
                Assert::IsTrue(due==(hz<=30.0 || (sequence&1)!=0));
                for(int output=0;output<4;++output)
                    Assert::IsTrue(due==InputFrameAnalysisDue(hz,sequence));
                if(due)++analyses;
            }
            Assert::AreEqual(hz<=30.0?120u:60u,analyses);
        }
    }


    TEST_METHOD(MissingSubtitleNeverReplaysMovieAcrossCueFlagModes) {
        for(bool trial:{false,true}) for(bool confirmedNoCue:{false,true}) {
            SubtitlePacketHoldFixture f;f.g.temporal.SetCueBoundaryForTesting(trial);f.Seed();
            for(uint64_t sequence=2;sequence<=7;++sequence) {
                f.Capture(sequence,false,false,1,1,false,24,confirmedNoCue);
                for(int output=0;output<4;++output) {
                    f.g.temporal.outputPts=double(sequence-1)/24+output*.005;
                    Assert::IsFalse(f.Select(11,7));
                    Assert::IsFalse(f.g.temporal.SubtitleFallbackActive());
                    Assert::AreEqual(sequence,f.g.temporal.FloorPacketSequence());
                    Assert::AreEqual(sequence,f.g.temporal.SelectedPacketSequence());
                    Assert::AreEqual(uint64_t(0),f.g.temporal.SelectedSubtitleSequence());
                    Assert::AreEqual(double(sequence-1)/24,f.g.temporal.SelectedPacketPts(),1e-9);
                    f.Render(11);f.AssertNewPixels();
                    RendererHdrStatus hdr;Assert::IsTrue(f.g.temporal.HdrStatusSnapshot(hdr));
                    Assert::AreEqual(sequence,hdr.sourceSequence);
                }
            }
            Assert::AreEqual(uint64_t(0),f.g.temporal.ProcessingSnapshot().subtitleFallbackOutputs);
        }
    }

    TEST_METHOD(NewCurrentCueWinsWithoutReplayingPreviousMovie) {
        SubtitlePacketHoldFixture f;f.Seed();f.Capture(2,false,false);
        Assert::IsFalse(f.Select());f.Render(11);f.AssertNewPixels();
        f.Capture(3,true,false,2);
        Assert::IsFalse(f.Select());Assert::AreEqual(uint64_t(3),f.g.temporal.SelectedPacketSequence());
        f.Render(11);f.AssertNewPixels(true);
        Assert::AreEqual(uint64_t(3),f.g.temporal.LastSubtitleSequence());
        f.Capture(4,false,false);
        Assert::IsFalse(f.Select());f.Render(11);f.AssertNewPixels();
        Assert::AreEqual(uint64_t(4),f.g.temporal.SelectedPacketSequence());
        Assert::AreEqual(uint64_t(0),f.g.temporal.LastSubtitleSequence());
    }
    TEST_METHOD(SmoothSubtitlePacketHoldRequiresProcessedCueAndCurrentGeometry) {
        // A merely captured cue is not a retained processed packet.
        {SubtitlePacketHoldFixture f;f.Capture(1,true,true);f.Capture(2,false,false);
            Assert::IsFalse(f.Select(11,7));f.Render(11);f.AssertNewPixels();}
        for(int fault=0;fault<6;++fault) {
            SubtitlePacketHoldFixture f;f.Seed();f.Capture(2,false,false);
            auto changed=f.geometry;changed.cleaned=false;
            uint64_t processingEpoch=11,viewportEpoch=7;
            if(fault==0)processingEpoch=12;
            if(fault==1)viewportEpoch=8;
            if(fault==2)changed.viewportEpoch=8;
            if(fault==3)changed.familyBase={0,4,64,60};
            if(fault==4)changed.sourceCrop={0,4,64,60};
            if(fault==5)changed.valid=false;
            Assert::IsTrue(f.g.temporal.AnnotatePresentation(2,changed));
            Assert::IsFalse(f.Select(processingEpoch,viewportEpoch),
                (L"Fallback crossed current geometry or policy fault "+std::to_wstring(fault)).c_str());
            f.Render(processingEpoch);f.AssertNewPixels();
        }
        // A trusted-to-engage ownership reason can change without changing
        // pixels or mapping. The held packet keeps its own truthful metadata.
        SubtitlePacketHoldFixture ownerOnly;ownerOnly.Seed();ownerOnly.Capture(2,false,false);
        auto current=ownerOnly.geometry;current.owner=2;current.cleaned=false;
        Assert::IsTrue(ownerOnly.g.temporal.AnnotatePresentation(2,current));
        Assert::IsFalse(ownerOnly.Select());ownerOnly.Render(11);ownerOnly.AssertNewPixels();
        Assert::AreEqual(uint64_t(2),ownerOnly.g.temporal.SelectedPacketSequence());
    }
    TEST_METHOD(SmoothSubtitlePacketHoldClearsAtSourceAndHistoryBoundaries) {
        for(int fault=0;fault<8;++fault) {
            SubtitlePacketHoldFixture f;f.Seed();
            if(fault==0)f.g.temporal.Clear();
            if(fault==1)f.g.temporal.ResetHistoryAfterSourceGap();
            if(fault==2)f.settings.mixer="linear";
            const auto generation=fault==3?uint64_t(2):uint64_t(1);
            const auto sequence=fault==5?uint64_t(3):fault==7?uint64_t(1):uint64_t(2);
            const double sourceHz=fault==6?30.0:24.0;
            f.Capture(sequence,false,false,1,generation,fault==4,sourceHz);
            Assert::IsFalse(f.Select(11,7),
                (L"Fallback survived source/history reset "+std::to_wstring(fault)).c_str());
            f.Render(11);f.AssertNewPixels();
        }
        SubtitlePacketHoldFixture f;f.Seed();f.settings.smoothMotion="off";
        f.Capture(2,false,false);Assert::IsFalse(f.g.temporal.Active());
        Assert::IsFalse(f.Select(11,7));f.Render(11);
        const auto pixel=f.g.Read(32,32);for(int c=0;c<3;++c)Assert::IsTrue(pixel[c]<20);
        Assert::AreEqual(uint64_t(0),f.g.temporal.LastSubtitleSequence());
        // Deinterlacing can remain active while Smooth Motion is Off. It must
        // still present the current empty cue without this new fallback.
        GpuFixture fields;MotionConfig::Settings fieldSettings;
        fieldSettings.smoothMotion="off";fieldSettings.deinterlace="force";
        for(uint64_t sequence=1;sequence<=2;++sequence) {
            const bool cue=sequence==1;fields.Upload(0,true);
            fields.temporal.Begin(fieldSettings,24,60,true,1,1,sequence,
                double(sequence-1)/24,false,true);
            Assert::IsTrue(fields.temporal.CaptureNativeComposition(fields.device->gpu,
                fields.input,sequence,[&fields,cue](const pl_frame&,const pl_deinterlace_params&,
                    pl_frame& clean,pl_tex& layer,pl_rect2d& bounds) {
                    fields.UploadComposition(false,cue?1:0);clean=fields.cleanInput;
                    layer=cue?fields.layer:nullptr;bounds={24,24,40,40};return true;
                },cue));
            auto geometry=f.geometry;geometry.cleaned=cue;
            Assert::IsTrue(fields.temporal.AnnotatePresentation(sequence,geometry));
            fields.temporal.outputPts=double(sequence-1)/24;
            auto params=SubtitlePacketHoldFixture::Parameters();
            Assert::IsTrue(fields.temporal.Active());Assert::IsFalse(fields.temporal.Mixing());
            Assert::IsFalse(fields.temporal.SelectSubtitleFallback(11,7,fields.input,
                fields.output,params,64,64));
            Assert::IsTrue(fields.temporal.Render(fields.renderer,fields.input,fields.output,params,11));
            const auto pixel=fields.Read(32,32);
            Assert::IsTrue(cue?(pixel[0]>230&&pixel[1]<20&&pixel[2]<20):
                (pixel[0]<20&&pixel[1]<20&&pixel[2]<20));
            Assert::AreEqual(cue?sequence:uint64_t(0),fields.temporal.LastSubtitleSequence());
        }
        // Auto bypasses Smooth Motion when source and display rates match.
        // The ordinary current picture remains authoritative in that mode.
        SubtitlePacketHoldFixture matched;matched.Seed();matched.settings.smoothMotion="auto";
        matched.Capture(2,false,false,1,1,false,24,false,24);
        Assert::IsFalse(matched.g.temporal.Active());Assert::IsFalse(matched.g.temporal.Mixing());
        Assert::IsFalse(matched.Select());matched.Render(11);
        const auto current=matched.g.Read(32,32);
        for(int c=0;c<3;++c)Assert::IsTrue(current[c]<20);
        Assert::AreEqual(uint64_t(0),matched.g.temporal.LastSubtitleSequence());
    }


    TEST_METHOD(MissingSubtitleUsesCurrentFloorBeforeTargetAcquisition) {
        for(bool trial:{false,true}) for(int fault=0;fault<4;++fault) {
            SubtitlePacketHoldFixture f;f.g.temporal.SetCueBoundaryForTesting(trial);
            f.geometry.outputContract=101;f.Seed();f.Capture(2,false,false);
            auto current=f.geometry;current.cleaned=false;
            if(fault==1)current.outputContract=102;
            if(fault==2)current.outputContract=0;
            Assert::IsTrue(f.g.temporal.AnnotatePresentation(2,current));
            pl_frame provisional{};provisional.crop=f.g.output.crop;
            auto params=SubtitlePacketHoldFixture::Parameters();
            const uint64_t contract=fault==1||fault==3?102:101;
            for(int draw=0;draw<8;++draw) {
                f.g.temporal.outputPts=1./24+draw*.001;
                Assert::IsFalse(f.g.temporal.SelectSubtitleFallback(11,7,f.g.input,
                    provisional,params,64,64,contract));
                Assert::AreEqual(uint64_t(2),f.g.temporal.SelectedPacketSequence());
                f.Render(11);f.AssertNewPixels();
                RendererHdrStatus hdr;Assert::IsTrue(f.g.temporal.HdrStatusSnapshot(hdr));
                Assert::AreEqual(uint64_t(2),hdr.sourceSequence);
            }
        }
    }

    TEST_METHOD(MissingSubtitleRemapsCurrentFloorWhenFinalTargetChanges) {
        for(bool cropChanged:{false,true}) {
            SubtitlePacketHoldFixture f;f.geometry.outputContract=101;f.Seed();
            f.Capture(2,false,false);const auto before=f.g.temporal.ProcessingSnapshot();
            pl_frame provisional{};provisional.crop=f.g.output.crop;
            auto params=SubtitlePacketHoldFixture::Parameters();
            Assert::IsFalse(f.g.temporal.SelectSubtitleFallback(11,7,f.g.input,
                provisional,params,64,64,101));
            if(cropChanged)f.g.output.crop={0,8,64,56};
            else f.g.output.color.transfer=PL_COLOR_TRC_GAMMA22;
            f.Render(11);
            Assert::AreEqual(before.sourceRenders+1,f.g.temporal.ProcessingSnapshot().sourceRenders);
            const auto verifyCurrent=[&](uint64_t sequence) {
                const auto glyph=f.g.Read(32,32),picture=f.g.Read(4,16);
                for(int c=0;c<3;++c){Assert::IsTrue(glyph[c]<20);Assert::IsTrue(picture[c]<20);}
                Assert::AreEqual(sequence,f.g.temporal.SelectedPacketSequence());
                Assert::AreEqual(uint64_t(0),f.g.temporal.SelectedSubtitleSequence());
                RendererHdrStatus hdr;Assert::IsTrue(f.g.temporal.HdrStatusSnapshot(hdr));
                Assert::AreEqual(sequence,hdr.sourceSequence);
            };
            verifyCurrent(2);provisional.crop=f.g.output.crop;
            for(int repeat=0;repeat<6;++repeat) {
                Assert::IsFalse(f.g.temporal.SelectSubtitleFallback(11,7,f.g.input,
                    provisional,params,64,64,101));
                f.Render(11);verifyCurrent(2);
                Assert::AreEqual(before.sourceRenders+1,f.g.temporal.ProcessingSnapshot().sourceRenders);
            }
            for(uint64_t sequence=3;sequence<=4;++sequence) {
                f.Capture(sequence,false,false);
                Assert::IsFalse(f.g.temporal.SelectSubtitleFallback(11,7,f.g.input,
                    provisional,params,64,64,101));
                f.Render(11);verifyCurrent(sequence);
            }
        }
    }
    TEST_METHOD(SmoothSubtitlePacketHoldRejectsChangedProcessedOutputContract) {
        for(int fault=0;fault<8;++fault) {
            SubtitlePacketHoldFixture f;f.Seed();f.Capture(2,false,false);
            auto source=f.g.input,target=f.g.output;auto params=SubtitlePacketHoldFixture::Parameters();
            int width=64,height=64;
            pl_peak_detect_params peak=pl_peak_detect_default_params;
            if(fault==0)source.crop={0,4,64,60};
            if(fault==1)source.rotation=PL_ROTATION_90;
            if(fault==2)target.crop={0,4,64,60};
            if(fault==3)target.rotation=PL_ROTATION_90;
            if(fault==4)target.color.transfer=PL_COLOR_TRC_GAMMA22;
            if(fault==5)target.repr.levels=PL_COLOR_LEVELS_LIMITED;
            if(fault==6)width=32;
            if(fault==7){peak.analysis_crop={0,.1f,1,.9f};params.peak_detect_params=&peak;}
            Assert::IsFalse(f.g.temporal.SelectSubtitleFallback(11,7,source,target,params,width,height),
                (L"Fallback crossed processed output contract "+std::to_wstring(fault)).c_str());
            Assert::AreEqual(uint64_t(2),f.g.temporal.SelectedPacketSequence());
        }
    }
    TEST_METHOD(SmoothSubtitlePacketHoldCannotCrossGpuOwners) {
        SubtitlePacketHoldFixture old;old.Seed();GpuFixture replacement;
        replacement.Upload(0);replacement.UploadComposition(false,0);
        old.g.temporal.Begin(old.settings,24,60,false,0,1,2,1./24,false,true);
        Assert::IsTrue(old.g.temporal.CaptureComposition(replacement.device->gpu,
            replacement.cleanInput,nullptr,2));
        auto geometry=old.geometry;geometry.cleaned=false;
        Assert::IsTrue(old.g.temporal.AnnotatePresentation(2,geometry));
        old.g.temporal.outputPts=1./24;
        auto params=SubtitlePacketHoldFixture::Parameters();
        Assert::IsFalse(old.g.temporal.SelectSubtitleFallback(11,7,replacement.input,replacement.output,params,64,64));
        Assert::IsTrue(old.g.temporal.Render(replacement.renderer,replacement.input,replacement.output,params,11));
        const auto pixel=replacement.Read(32,32);for(int c=0;c<3;++c)Assert::IsTrue(pixel[c]<20);
        Assert::AreEqual(uint64_t(0),old.g.temporal.LastSubtitleSequence());
        old.g.temporal.Clear(); // Release resources before their GPU owner dies.
    }
    TEST_METHOD(SourceGapRetainsProgramsButClearsSubtitlePixelsAndHdrState) {
        for(bool explicitBacklog:{false,true}) {
            GpuFixture g;MotionConfig::Settings settings;
            settings.smoothMotion="always";settings.mixer="oversample";settings.deinterlace="off";
            g.cleanInput.color=pl_color_space_hdr10;g.cleanInput.color.hdr.max_luma=1000;
            g.UploadComposition(true,1);
            g.temporal.Begin(settings,24,60,false,0,1,10,0,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,10));
            g.temporal.outputPts=0;
            auto params=pl_render_default_params;params.deband_params=nullptr;params.dither_params=nullptr;
            params.peak_detect_params=&pl_peak_detect_high_quality_params;
            Assert::IsTrue(g.temporal.Render(g.renderer,g.cleanInput,g.output,params,7));
            g.temporal.MarkSubmitted();pl_gpu_finish(g.device->gpu);
            const auto processingRenderer=g.temporal.ProcessingRenderer(g.renderer);
            RendererHdrStatus status;Assert::IsTrue(g.temporal.HdrStatusSnapshot(status));
            Assert::AreEqual(uint64_t(10),status.sourceSequence);
            pl_hdr_metadata peak{};
            Assert::IsTrue(pl_renderer_get_hdr_metadata(processingRenderer,&peak),
                L"Control must create actual HDR peak state before recovery");
            const auto before=g.temporal.ProcessingSnapshot();
            Assert::AreEqual(uint64_t(1),before.sourceRendererCreations);
            if(explicitBacklog)g.temporal.ResetHistoryAfterSourceGap();
            g.temporal.Begin(settings,24,60,false,0,1,13,3./24,false,true);
            Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
            Assert::AreEqual(uint64_t(0),g.temporal.SelectedPacketSequence());
            Assert::AreEqual(uint64_t(0),g.temporal.SelectedSubtitleSequence());
            Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
            Assert::IsFalse(g.temporal.HdrStatusSnapshot(status));
            Assert::IsFalse(pl_renderer_get_hdr_metadata(processingRenderer,&peak),
                L"Compiled program reuse must not retain detected peaks");
            Assert::AreEqual(before.sourceRendererCreations,g.temporal.ProcessingSnapshot().sourceRendererCreations);
            Assert::AreEqual(before.sourceRendererHistoryFlushes+1,g.temporal.ProcessingSnapshot().sourceRendererHistoryFlushes);

            // The new packet is dark and has no glyph layer. No old bright
            // movie pixels, red caption, or old HDR-source identity may leak.
            g.UploadComposition(false,0);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,13));
            g.temporal.outputPts=3./24;
            Assert::IsTrue(g.temporal.Render(g.renderer,g.cleanInput,g.output,params,7));
            const auto pixel=g.Read(32,32);
            Assert::IsTrue(pixel[0]<5 && pixel[1]<5 && pixel[2]<5,GpuFixture::PixelText(pixel).c_str());
            Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
            Assert::IsTrue(g.temporal.HdrStatusSnapshot(status));Assert::AreEqual(uint64_t(13),status.sourceSequence);
            Assert::AreEqual(before.sourceRendererCreations,g.temporal.ProcessingSnapshot().sourceRendererCreations);
            Assert::IsTrue(g.temporal.ProcessingRenderer(g.renderer)==processingRenderer);
            const auto recovered=g.temporal.ProcessingSnapshot();
            g.temporal.outputPts=3./24+.005;
            Assert::IsTrue(g.temporal.Render(g.renderer,g.cleanInput,g.output,params,7));
            Assert::AreEqual(recovered.sourceRenders,g.temporal.ProcessingSnapshot().sourceRenders);
            Assert::IsTrue(g.temporal.ProcessingSnapshot().sourceReuses>recovered.sourceReuses);
            g.temporal.Clear();
            Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
            g.temporal.Begin(settings,24,60,false,0,1,14,4./24,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,14));
            g.temporal.outputPts=4./24;
            Assert::IsTrue(g.temporal.Render(g.renderer,g.cleanInput,g.output,params,7));
            Assert::AreEqual(before.sourceRendererCreations+1,g.temporal.ProcessingSnapshot().sourceRendererCreations);
        }
    }
    TEST_METHOD(HardTemporalBoundariesStillReleaseProcessingRenderer) {
        for(int boundary=0;boundary<5;++boundary) {
            GpuFixture g;MotionConfig::Settings settings;
            settings.smoothMotion="always";settings.mixer="oversample";settings.deinterlace="off";
            g.Upload(128);g.temporal.Begin(settings,24,60,false,0,1,10,1,false);
            Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,10));g.temporal.outputPts=1;g.Draw();
            const auto before=g.temporal.ProcessingSnapshot();
            auto generation=uint64_t(1),sequence=uint64_t(13);double pts=1+3./24;bool discontinuity=false;
            if(boundary==0)++generation;
            if(boundary==1)settings.mixer="linear";
            if(boundary==2)discontinuity=true;
            if(boundary==3){sequence=9;pts=.9;}
            if(boundary==4){sequence=11;pts=2;}
            g.temporal.Begin(settings,24,60,false,0,generation,sequence,pts,discontinuity);
            Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
            Assert::AreEqual(before.sourceRendererHistoryFlushes,g.temporal.ProcessingSnapshot().sourceRendererHistoryFlushes);
            Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,sequence));g.temporal.outputPts=pts;g.Draw();
            Assert::AreEqual(before.sourceRendererCreations+1,g.temporal.ProcessingSnapshot().sourceRendererCreations);
        }
    }
    TEST_METHOD(SourceGapRendererProgramsCannotCrossGpuOwners) {
        GpuFixture first,second;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="oversample";settings.deinterlace="off";
        first.UploadComposition(false,1);
        first.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(first.temporal.CaptureComposition(first.device->gpu,first.cleanInput,first.layer,1));
        first.temporal.outputPts=0;
        auto params=pl_render_fast_params;
        Assert::IsTrue(first.temporal.Render(first.renderer,first.cleanInput,first.output,params));
        const auto before=first.temporal.ProcessingSnapshot();
        first.temporal.ResetHistoryAfterSourceGap();
        first.temporal.Begin(settings,24,60,false,0,1,4,3./24,false,true);
        second.UploadComposition(true,0);
        Assert::IsTrue(first.temporal.CaptureComposition(second.device->gpu,second.cleanInput,nullptr,4));
        first.temporal.outputPts=3./24;
        Assert::IsTrue(first.temporal.Render(second.renderer,second.cleanInput,second.output,params));
        Assert::AreEqual(before.sourceRendererCreations+1,first.temporal.ProcessingSnapshot().sourceRendererCreations);
        const auto pixel=second.Read(32,32);
        Assert::IsTrue(pixel[0]>220 && pixel[1]>220 && pixel[2]>220,GpuFixture::PixelText(pixel).c_str());
        Assert::AreEqual(uint64_t(0),first.temporal.LastSubtitleSequence());
        // Release the retained second-device owner before that fixture dies.
        first.temporal.Clear();
    }
    TEST_METHOD(FilmFiCadenceTracksSparseComposedFlipCreditsWithoutRewindingPts) {
        constexpr double source=24000./1001.,display=60.,delivered=59.9507;
        constexpr int64_t frequency=10000000;
        MotionConfig::Settings cfg{};
        cfg.filmFi=true;cfg.smoothMotion="off";cfg.deinterlace="off";
        TemporalRenderer tr;
        VpFilmFi::Cadence cadence;
        int draws=0;
        double next=-2./source,lastHz=display;
        // Ten minutes would accumulate almost 30 excess draws at fixed 60.
        for(int i=0;i<14400;++i) {
            const double hz=cadence.Hz(display,2,3);
            Assert::IsTrue(hz<=display && hz>=display*.9985 && std::abs(hz-lastHz)<display*.000076);
            tr.Begin(cfg,source,display,false,0,1,i+1,i/source,false,false,false,
                EOTF::UNKNOWN,ColorSpace::UNKNOWN,false,hz);
            Assert::IsTrue(tr.FilmFiActive() && !tr.skipOutput);
            Assert::IsTrue(tr.outputs.size()==2 || tr.outputs.size()==3);
            Assert::AreEqual(hz,tr.ScheduledOutputRateHz(),1e-8);
            for(double pts:tr.outputs) {
                Assert::AreEqual(next,pts,1e-8);
                next+=1./hz;
                // Only one of every five draws waits. Vary the position of
                // that wait and alternate expensive source vs cheap reuse.
                const bool waited=draws%5==(draws/120)%5;
                const auto ready=4273730303873LL+std::llround(draws*double(frequency)/delivered)
                    +(draws%7-3)*100+(waited?0:30000);
                cadence.Observe(ready,ready+(pts==tr.outputs.front()?90000:3200),frequency,waited?5.:.002);
                ++draws;
            }
            lastHz=hz;
        }
        Assert::AreEqual(delivered,cadence.MeasuredHz(),.001);
        Assert::AreEqual(delivered,lastHz,.001);
        Assert::IsTrue(std::abs(draws-14400.*delivered/source)<2.);
        Assert::AreEqual(2000./source,tr.DelayMs(),1e-6);
        cfg.filmFi=false;cfg.smoothMotion="always";
        tr.Begin(cfg,source,display,false,0,1,14401,14400./source,false,false,false,
            EOTF::UNKNOWN,ColorSpace::UNKNOWN,false,lastHz);
        Assert::AreEqual(display,tr.ScheduledOutputRateHz(),1e-8);
    }
    TEST_METHOD(FilmFiCadenceRejectsBusyPollsOverloadAndSpuriousSlowWindows) {
        const auto check=[](double requested,double delivered,double waitMs,bool late,bool disturbed) {
            VpFilmFi::Cadence cadence;
            for(int i=0;i<960;++i) {
                Assert::AreEqual(requested,cadence.Hz(requested,1,1));
                const auto ready=10000000LL+std::llround(i*1.e7/delivered)+
                    (disturbed && i>=240 && i<360 ? 16500 : 0);
                cadence.Observe(ready,ready+(late?160000:4000),10000000,i%2?waitMs:0.);
            }
            Assert::AreEqual(requested,cadence.Hz(requested,1,1));
        };
        check(60000./1001.,60000./1001.,6.,false,false); // matched
        check(60000./1001.,59.9507,6.,false,false);      // spare capacity
        check(60.,59.9507,.01,false,false);               // already free
        check(60.,59.9507,4.,true,false);                 // heavy draws
        check(60.,59.9507,21.,false,false);               // timeout
        check(60.,59.8,4.,false,false);                   // outside the rate bound
        check(60.,60.,4.,false,true);                     // single delayed window
    }
    TEST_METHOD(FilmFiCadenceDropsStaleEvidenceOnChangesAndStalls) {
        constexpr int64_t frequency=10000000;
        VpFilmFi::Cadence cadence;
        int64_t ready=0;
        const auto acquire=[&] {
            cadence.Reset();
            for(int i=0;i<480;++i) {
                const double hz=cadence.Hz(60.,1,1);
                if(i<360)Assert::AreEqual(60.,hz);
                ready=frequency+std::llround(i*double(frequency)/59.9507);
                cadence.Observe(ready,ready+4000,frequency,i%2?8.:.001);
            }
            Assert::AreEqual(59.9507,cadence.Hz(60.,1,1),.001);
        };
        acquire();Assert::AreEqual(60.,cadence.Hz(60.,2,1));
        acquire();Assert::AreEqual(60.,cadence.Hz(60.,1,2));
        acquire();Assert::AreEqual(59.94,cadence.Hz(59.94,1,1));
        acquire();cadence.Observe(ready,ready+4000,frequency,8.);
        Assert::AreEqual(0.,cadence.MeasuredHz());
        acquire();cadence.Observe(ready+frequency,ready+frequency+4000,frequency,8.);
        Assert::AreEqual(0.,cadence.MeasuredHz());
        for(int i=0;i<20;++i)cadence.Hz(60.,1,1);
        Assert::AreEqual(60.,cadence.Hz(60.,1,1));
        acquire();cadence.Reset();
        Assert::AreEqual(0.,cadence.MeasuredHz());
        Assert::AreEqual(60.,cadence.Hz(60.,1,1));
    }
    TEST_METHOD(FilmFiSportsRequiresMatchedProgressiveRatesAndExplicitOptIn) {
        MotionConfig::Settings cfg{};
        const double ntsc=60000./1001.;
        cfg.filmFiSports=true;
        auto enabled=[&](double in,double out,bool fields=false) {
            return TemporalRenderer::WillFilmFi(cfg,in,out,fields,1);
        };
        Assert::IsFalse(enabled(60,60));
        cfg.filmFi=true;
        Assert::IsTrue(enabled(ntsc,59.941) && enabled(60,60));
        Assert::IsFalse(enabled(ntsc,60) || enabled(60,ntsc) || enabled(60,60,true));
        for(double rate:{0.,24.,25.,29.97,30.,50.,75.,120.})
            Assert::IsFalse(enabled(rate,60) || enabled(rate,rate));
        Assert::AreEqual(ntsc,TemporalRenderer::FilmFiStartupRate(cfg,0.,ntsc,59.941,false,0));
        cfg.deinterlace="force";
        Assert::IsFalse(enabled(60,60));
        cfg.filmFiSports=false;cfg.deinterlace="off";
        Assert::IsTrue(enabled(24,60) && !enabled(60,60));
    }
    TEST_METHOD(MatchedMotionCutRetainsIncomingPacketAndRepeatsOnlySelectedOutput) {
        GpuFixture g;
        auto& t=g.temporal;
        constexpr double hz=60000./1001;
        for (bool film : {true,false}) {
            MotionConfig::Settings cfg{};
            cfg.filmFi=cfg.filmFiSports=film;
            cfg.filmFiSportsFps=60;
            cfg.smoothMotion="always"; cfg.mixer="linear";
            for (uint64_t seq=1;seq<=11;++seq) {
                t.Begin(cfg,hz,hz,false,0,1,seq,seq/hz,false);
                Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                Assert::AreEqual(seq>2 ? 2U : 0U,t.MatchedHistoryFrames(seq));
                if (seq<=2 || seq==5) continue; // retire output 3, retain input 5
                Assert::AreEqual(seq-2,t.SelectedPacketSequence());
                auto params=pl_render_fast_params;
                Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                t.MarkSubmitted();
                if (seq==7) {
                    const auto depth=t.HistoryDepth();
                    t.Begin(cfg,hz,hz,false,0,1,seq,seq/hz,false,false,true);
                    Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                    Assert::AreEqual(depth,t.HistoryDepth());
                    Assert::AreEqual(uint64_t(5),t.SelectedPacketSequence());
                    Assert::AreEqual(2U,t.MatchedHistoryFrames(seq));
                    Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                    t.MarkSubmitted();
                }
            }
        }
    }
    TEST_METHOD(FilmFiMovieTrimKeepsPendingPicturesAndSkipsOnlyRetiredTicks) {
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings cfg{};cfg.filmFi=true;
        // The live failure trimmed 5016 after the final output selecting
        // 5013. Trim again before that hole reaches the delayed timeline,
        // then retire two more at once with a full eight-packet history.
        constexpr uint64_t ids[]={5011,5012,5013,5014,5015,5017,5019,5020,
            5021,5024,5025,5026,5027,5028,5029};
        constexpr size_t count=sizeof(ids)/sizeof(ids[0]);
        const auto run=[&](double hz,double display,bool complete) {
            t.Clear();
            const auto pts=[&](uint64_t id){return 685000.0+double(id-ids[0])/hz;};
            const auto tick=[&](uint64_t id){
                return int(std::ceil((double(id-ids[0])+2.)*display/hz-1e-7));
            };
            const auto caption=[](uint64_t id){return id==5014 || id==5015;};
            for(size_t i=0;i<count;++i) {
                const auto id=ids[i];
                t.Begin(cfg,hz,display,false,0,1,id,pts(id),false,complete);
                Assert::IsTrue(t.FilmFiActive() && !t.skipOutput && t.outputs.size()<=3);
                Assert::AreEqual(2000./hz,t.DelayMs(),1e-7);
                const float color[]={float(id%3==0),float(id%3==1),float(id%3==2),1};
                pl_tex_clear(g.device->gpu,g.clean,color);
                if(complete) {
                    Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,id,caption(id)));
                    TemporalRenderer::CueMixEvidence e{};
                    e.contextFingerprint=1;
                    e.status=caption(id)?decltype(e.status)::Present:decltype(e.status)::ConfirmedAbsent;
                    e.cue=1;e.glyphFingerprint=2;e.placementFingerprint=3;e.captionBounds={4,4,12,12};
                    Assert::IsTrue(t.AnnotateCueMixEvidence(id,e));
                } else Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,id));
                if(i && id!=ids[i-1]+1)
                    Assert::IsFalse(t.FilmFiPair(t.HistoryDepth()-2,g.cleanInput));
                if(i<2)continue;
                const auto anchor=ids[i-2];
                int slot=tick(anchor);
                Assert::AreEqual(size_t(tick(anchor+1)-slot),t.outputs.size());
                for(double output:t.outputs) {
                    Assert::AreEqual(pts(ids[0])-2./hz+slot++/display,output,1e-7);
                    t.outputPts=output;
                    Assert::AreEqual(anchor,t.SelectedPacketSequence());
                    Assert::AreEqual(pts(anchor),t.SelectedPacketPts(),1e-8);
                    if(complete) {
                        auto params=pl_render_fast_params;
                        Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                        Assert::AreEqual(caption(anchor)?anchor:uint64_t(0),t.LastSubtitleSequence());
                        RendererHdrStatus hdr{};
                        Assert::IsTrue(t.HdrStatusSnapshot(hdr) && hdr.sourceSequence==anchor);
                        const auto pixels=g.Read(20,20);
                        for(unsigned c=0;c<3;++c)
                            Assert::IsTrue(c==anchor%3?pixels[c]>230:pixels[c]<20);
                    }
                    t.MarkSubmitted();
                }
                if(i+1<count && ids[i+1]!=id+1)
                    Assert::IsTrue(t.RecoverAfterQueueTrim(id,size_t(ids[i+1]-id-1),ids[i+1]));
            }
        };
        run(24000./1001.,60000./1001.,true);
        run(24000./1001.,59.941,false);
        run(24.,48.,false);
        run(25.,50.,false);
        run(30.,59.94,false);
    }
    TEST_METHOD(FilmFiMovieTrimRejectsPartialBatchAndInvalidatesStaleProof) {
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings cfg{};cfg.filmFi=true;
        enum Fault { Partial, WrongCount, MissingInput, WrongPts, Discontinuity,
            Generation, Format, Composition, Rate, Repeat };
        for(auto fault:{Partial,WrongCount,MissingInput,WrongPts,Discontinuity,
                        Generation,Format,Composition,Rate,Repeat}) {
            t.Clear();
            for(uint64_t id=1;id<=3;++id) {
                t.Begin(cfg,24.,60.,false,0,1,id,id/24.,false);
                Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,id));
            }
            Assert::IsTrue(t.outputs.size()>1);
            t.outputPts=fault==Partial?t.outputs.front():t.outputs.back();
            t.MarkSubmitted();
            const bool arm=t.RecoverAfterQueueTrim(3,fault==WrongCount?2:1,5);
            Assert::AreEqual(fault!=Partial && fault!=WrongCount,arm);
            if(arm) {
                const uint64_t id=fault==MissingInput?6:5;
                t.Begin(cfg,24.,fault==Rate?48.:60.,false,0,1+(fault==Generation),
                    id,(id+(fault==WrongPts))/24.,fault==Discontinuity,
                    fault==Composition,fault==Repeat,fault==Format?EOTF::PQ:EOTF::UNKNOWN);
            }
            Assert::IsTrue(!t.HistoryDepth() && !t.SelectedPacketSequence());
        }
    }
    TEST_METHOD(FilmFiNative60MissingProviderAndModeChangeKeepCurrentOriginal) {
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings cfg{};
        cfg.filmFi=true;cfg.filmFiSports=true;cfg.filmFiSportsFps=60;
        for(uint64_t seq=1;seq<=23;++seq) {
            cfg.filmFiStrength=seq<9?30:seq<15?60:100;
            t.Begin(cfg,60.,60.,false,0,1,seq,seq/60.,false);
            Assert::IsTrue(t.FilmFiActive() && t.outputs.size()==1);
            Assert::AreEqual(2000./60.,t.DelayMs(),1e-7);
            float color[4]={0,0,0,1};color[seq%3]=1;
            pl_tex_clear(g.device->gpu,g.clean,color);
            Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
            if(seq<3)continue;
            Assert::AreEqual(seq-2,t.SelectedPacketSequence());
            auto params=pl_render_fast_params;
            Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
            t.MarkSubmitted();
            auto pixels=g.ReadPixels();
            for(int c=0;c<3;++c)Assert::IsTrue((seq-2)%3==c?pixels[c]>230:pixels[c]<20);
        }
        auto counts=t.ProcessingSnapshot();
        Assert::AreEqual(uint64_t(21),counts.nativeFallbacks);
        for(const char* variant:{"native_ultra","native_five","native_adaptive","native_five_adaptive"}) {
            cfg.filmFiSportsMode=variant;
            for(uint64_t seq=1;seq<=6;++seq) {
                t.Begin(cfg,60.,60.,false,0,1,seq,seq/60.,false);
                if(seq==1)Assert::AreEqual(size_t(0),t.HistoryDepth());
                Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                if(seq<=2)continue;
                auto params=pl_render_fast_params;
                Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                t.MarkSubmitted();
                Assert::AreEqual(seq-2,t.SelectedPacketSequence());
            }
        }
        Assert::AreEqual(uint64_t(37),t.ProcessingSnapshot().nativeFallbacks);
        Assert::AreEqual(uint64_t(0),counts.nativeBlends);
        cfg.filmFiSportsFps=30;
        t.Begin(cfg,60.,60.,false,0,1,24,24./60.,false);
        Assert::AreEqual(size_t(0),t.HistoryDepth());
    }

    TEST_METHOD(FilmFiSportsOriginalFallbackKeepsExactMiddleCadenceAndResets) {
        // No provider in the VSTest folder. Exercise real output pixels,
        // timestamp jitter, parity, repeated input, a gap and an Off toggle.
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings cfg{};
        cfg.filmFi=true;cfg.filmFiSports=true;cfg.filmFiStrength=100;
        const double rate=60000./1001.;
        auto pts=[&](uint64_t seq){return seq/rate+(seq%2)*.000005;};
        for(uint64_t origin:{1ULL,40ULL}) {
            for(uint64_t seq=origin;seq<origin+26;++seq) {
                if(seq==origin+11)cfg.filmFiStrength=50;
                t.Begin(cfg,rate,59.941,false,0,1,seq,pts(seq),false,false,false,
                    EOTF::UNKNOWN,ColorSpace::UNKNOWN,seq%5==0,59.90);
                Assert::IsTrue(t.FilmFiActive() && t.outputs.size()==1);
                Assert::AreEqual(2000./rate,t.DelayMs(),1e-7);
                float color[4]={0,0,0,1};color[seq%3]=1;
                pl_tex_clear(g.device->gpu,g.clean,color);
                Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                if(seq<origin+2) {
                    Assert::AreEqual(uint64_t(0),t.SelectedPacketSequence());
                    continue;
                }
                const auto scheduled=seq-2;
                Assert::AreEqual(scheduled,t.SelectedPacketSequence());
                Assert::AreEqual(pts(scheduled),t.outputs.front(),1e-9);
                auto params=pl_render_fast_params;
                Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                t.MarkSubmitted();
                const auto pixels=g.ReadPixels();
                for(int c=0;c<3;++c)
                    Assert::IsTrue(scheduled%3==c?pixels[c]>230:pixels[c]<20);
                if(seq==origin+9) {
                    const auto depth=t.HistoryDepth();
                    t.Begin(cfg,rate,59.941,false,0,1,seq,pts(seq),false,false,true);
                    Assert::AreEqual(scheduled,t.SelectedPacketSequence());
                    Assert::AreEqual(depth,t.HistoryDepth());
                }
            }
        }
        const auto stats=t.ProcessingSnapshot();
        Assert::AreEqual(uint64_t(48),stats.outputRenders);
        Assert::AreEqual(uint64_t(24),stats.filmFiOriginal);
        Assert::AreEqual(uint64_t(24),stats.filmFiFallback);
        Assert::AreEqual(stats.filmFiFallback,stats.filmFiReasons.Total());
        Assert::AreEqual(uint64_t(0),stats.filmFiGenerated);
        cfg.filmFi=false;
        t.Begin(cfg,rate,59.941,false,0,1,66,pts(66),false);
        Assert::IsFalse(t.Active());
        Assert::AreEqual(size_t(0),t.HistoryDepth());
        Assert::AreEqual(pts(66),t.outputs.front(),1e-9);
    }
    TEST_METHOD(FilmFiSportsThirdsResetOnLiveSwitchAndRetainBothRealFramesOnFallback) {
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings cfg{};
        cfg.filmFi=true;cfg.filmFiSports=true;cfg.filmFiStrength=100;
        uint64_t seq=101;
        const double hz=60000./1001.;
        const auto time=[&](uint64_t id) {return id/hz+(id%3)*.000002;};
        for(int fps:{30,20,30,20}) {
            cfg.filmFiSportsFps=fps;
            const uint64_t distance=60/fps;
            const auto before=t.ProcessingSnapshot();
            for(uint64_t step=0;step<distance+12;++step,++seq) {
                t.Begin(cfg,hz,59.941,false,0,1,seq,time(seq),false);
                Assert::IsTrue(t.FilmFiActive() && t.outputs.size()==1);
                Assert::AreEqual(1000.*distance/hz,t.DelayMs(),1e-7);
                if(!step)Assert::AreEqual(size_t(0),t.HistoryDepth());
                float color[4]={0,0,0,1};
                color[seq%3]=1;
                pl_tex_clear(g.device->gpu,g.clean,color);
                Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                if(step<distance) {
                    Assert::AreEqual(uint64_t(0),t.SelectedPacketSequence());
                    continue;
                }
                const uint64_t due=seq-distance;
                Assert::AreEqual(due,t.SelectedPacketSequence());
                Assert::AreEqual(time(due),t.outputs.front(),1e-9);
                auto params=pl_render_fast_params;
                Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                t.MarkSubmitted();
                const auto pixels=g.ReadPixels();
                for(int channel=0;channel<3;++channel)
                    Assert::IsTrue(due%3==channel ? pixels[channel]>230 : pixels[channel]<20);
            }
            const auto& after=t.ProcessingSnapshot();
            Assert::AreEqual(uint64_t(12),after.outputRenders-before.outputRenders);
            Assert::AreEqual(12/distance,after.filmFiOriginal-before.filmFiOriginal);
            Assert::AreEqual(12-12/distance,after.filmFiFallback-before.filmFiFallback);
            Assert::AreEqual(uint64_t(0),after.filmFiGenerated);
        }
        cfg.filmFi=false;
        t.Begin(cfg,hz,59.941,false,0,1,seq,time(seq),false);
        Assert::IsFalse(t.Active());
        Assert::AreEqual(size_t(0),t.HistoryDepth());
    }
    TEST_METHOD(FilmFiStartsOnHdmiModeThenAcceptsMeasuredRateWithoutRestarting) {
        MotionConfig::Settings cfg{};
        cfg.filmFi=true; cfg.smoothMotion="off"; cfg.deinterlace="off";
        const double nominal=24000./1001.,display=60000./1001.;
        auto rate=[&](double measured,double mode,double output,bool interlaced=false) {
            return TemporalRenderer::FilmFiStartupRate(cfg,measured,mode,output,interlaced,0);
        };
        Assert::AreEqual(nominal,rate(0,nominal,display));
        Assert::AreEqual(0.,rate(0,display,display));
        Assert::AreEqual(0.,rate(0,nominal,display,true));
        Assert::AreEqual(0.,rate(0,nominal,nominal));
        Assert::AreEqual(display,rate(display,nominal,display));
        TemporalRenderer tr;
        double next=-2./nominal;
        for(int i=0;i<125;++i) {
            const double hz=rate(i<119?0.:23.976551,nominal,display);
            tr.Begin(cfg,hz,display,false,0,1,i+1,i/nominal,false,false);
            Assert::IsTrue(tr.FilmFiActive());
            Assert::AreEqual(2,int(std::round(tr.DelayMs()*hz/1000.)));
            Assert::IsFalse(tr.outputs.empty());
            for(const auto pts:tr.outputs) {
                Assert::AreEqual(next,pts,1e-9);
                next+=1./display;
            }
        }
        cfg.filmFi=false;
        Assert::AreEqual(0.,rate(0,nominal,display));
    }
    TEST_METHOD(FilmFiStrengthChangePreservesScheduleAndPendingPreparationProtectsRawPackets) {
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="off";settings.mixer="mitchell_clamp";settings.filmFi=true;
        for(uint64_t seq=1;seq<=5;++seq) {
            if(seq==3)settings.filmFiStrength=85;
            if(seq==4){settings.smoothMotion="always";settings.mixer="oversample";}
            if(seq==5)settings.smoothMotion="off";
            t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,false,false,
                EOTF::UNKNOWN,ColorSpace::UNKNOWN,seq==2);
            Assert::IsTrue(t.FilmFiActive());
            Assert::AreEqual(2000./24,t.DelayMs(),1e-6);
            Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
            Assert::AreEqual(size_t(seq),t.HistoryDepth());
            if(seq==3)Assert::AreEqual(uint64_t(1),t.SelectedPacketSequence());
        }
        Assert::IsFalse(t.FilmFiPair(0,g.cleanInput));
        Assert::IsFalse(t.FilmFiPair(1,g.cleanInput));
        Assert::IsTrue(t.FilmFiPair(2,g.cleanInput));
    }
    TEST_METHOD(FilmFiSubtitleReadinessKeepsClockRendererAndScheduledPixels) {
        using Cue=TemporalRenderer::CueMixEvidence;
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="off";settings.filmFi=true;settings.deinterlace="off";
        const auto pending=[](uint64_t seq){return seq<=5 || (seq>=9 && seq<=11);};
        uint64_t ticks=0;
        for(uint64_t seq=1;seq<=18;++seq) {
            const bool raw=pending(seq);
            t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,true,false,
                EOTF::SDR,ColorSpace::REC_709,raw);
            Assert::IsTrue(t.FilmFiActive() && t.CompositionEnabled() && !t.skipOutput);
            Assert::AreEqual(raw,t.RawSubtitleFallback());
            Assert::AreEqual((std::min)(size_t(seq-1),size_t(8)),t.HistoryDepth());
            bool captured=false;
            if(raw) {
                g.Upload(seq%2?255:0);
                Assert::IsTrue(t.Capture(g.device->gpu,g.input,seq,nullptr,{},&captured));
            } else {
                g.UploadComposition(seq%2!=0,0);
                Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,false,&captured));
            }
            Assert::IsTrue(captured);
            Assert::IsTrue(t.AnnotateCueMixEvidence(seq,{Cue::Status::ConfirmedAbsent,0,0,0,1}));
            if(seq>1)Assert::AreEqual(raw==pending(seq-1),t.FilmFiPair(t.HistoryDepth()-2,g.input));
            for(double pts:t.outputs) {
                t.outputPts=pts;
                if(seq<=2) {Assert::IsTrue(pts<0);continue;}
                const uint64_t floor=1+ticks*2/5;
                Assert::AreEqual(ticks/60.,pts,1e-7);
                Assert::AreEqual(floor,t.SelectedPacketSequence());
                Assert::AreEqual(!pending(floor),t.CompleteCompositionSelected());
                Assert::AreEqual(!pending(floor),t.PreparesComposedSources());
                pl_deband_params deband{};
                auto params=pl_render_fast_params;params.deband_params=&deband;
                const auto input=t.NlsPreparationInput(g.input,params);
                Assert::IsTrue(input.num_planes==1 && input.planes[0].texture);
                const auto expected=pending(floor)?g.source:g.clean;
                Assert::IsTrue(input.planes[0].texture->params.format==expected->params.format);
                Assert::AreEqual(pending(floor),params.deband_params!=nullptr);
                // The test payload has no provider. Every tick must display
                // its own floor, never the newest or the previous batch.
                for(int channel:g.Draw())Assert::IsTrue(floor%2?channel>230:channel<20);
                t.MarkSubmitted();
                ++ticks;
            }
        }
        Assert::AreEqual(uint64_t(40),ticks);
        Assert::AreEqual(uint64_t(1),t.ProcessingSnapshot().sourceRendererCreations);
        Assert::AreEqual(uint64_t(0),t.ProcessingSnapshot().sourceRendererHistoryFlushes);
        t.Begin(settings,24,60,false,0,1,19,18./24,false,true,false,EOTF::PQ,ColorSpace::BT_2020,true);
        Assert::AreEqual(size_t(0),t.HistoryDepth(),L"A real format transition must retire the queue");
    }
    TEST_METHOD(FilmFiCaptionProjectionUsesCurrentCropAndTargetWithoutChangingMovieGeometry) {
        const pl_rect2df source{0,280,3840,1880},target{240,140,2160,940};
        pl_rect2d result{};
        auto map=[&](pl_rect2d bounds) {
            return TemporalRenderer::MapFilmFiCaption(bounds,3840,2160,source,2400,1080,target,result);
        };
        Assert::IsTrue(map({801,1599,3039,1801}));
        Assert::IsTrue(result.x0==638 && result.y0==797 && result.x1==1762 && result.y1==903);
        Assert::IsFalse(map({800,1880,3040,1900}));
        Assert::IsFalse(map({0,0,3840,280}));
        Assert::IsFalse(map({0,200,3841,1900}));
        Assert::IsTrue(TemporalRenderer::MapFilmFiCaption({0,1000,600,1080},1920,1080,{},
            3840,2160,{},result));
        Assert::IsTrue(result.x0==0 && result.y0==1996 && result.x1==1204 && result.y1==2160);
        Assert::IsFalse(TemporalRenderer::MapFilmFiCaption({1,2,40,50},64,64,{64,0,0,64},64,64,{},result));
    }
    TEST_METHOD(FilmFiCompleteCaptionPairsRequireStableCueAndValidPixelBounds) {
        using Cue=TemporalRenderer::CueMixEvidence;
        using Status=Cue::Status;
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="off";settings.filmFi=true;settings.deinterlace="off";
        settings.filmFiSportsFps=60;settings.filmFiSportsMode="native_five_adaptive";
        const Cue stable{Status::Present,7,101,201,301,{24,24,40,40}};
        const Cue clear{Status::ConfirmedAbsent,0,0,0,301};
        for(bool native:{false,true}) {
            settings.filmFiSports=native;
            const double hz=native?60000./1001.:24.;
            const auto check=[&](Cue first,Cue second,bool expected) {
                t.ResetHistoryAfterSourceGap();
                for(uint64_t seq=1;seq<=2;++seq) {
                    const auto& proof=seq==1?first:second;
                    const bool caption=proof.status!=Status::ConfirmedAbsent;
                    // Change only the background between complete RGB packets.
                    std::vector<float> picture(64*64*4,1.f);
                    for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                        if(caption && x>=24 && x<40 && y>=24 && y<40)continue;
                        picture[(y*64+x)*4+(seq==1?0:2)]=0.f;
                    }
                    g.UploadFloatPixels(g.clean,picture);
                    t.Begin(settings,hz,native?hz:60.,false,0,1,seq,(seq-1)/hz,false,true);
                    Assert::IsTrue(t.FilmFiActive() && t.CompositionEnabled());
                    Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,caption));
                    Assert::IsTrue(t.AnnotateCueMixEvidence(seq,proof));
                }
                Assert::AreEqual(expected,t.FilmFiPair(0,g.cleanInput));
            };
            check(stable,stable,true);
            check(clear,clear,true);
            check(stable,clear,false);
            check(clear,stable,false);
            check(stable,{},false);
            check({},stable,false);
            for(auto member:{&Cue::cue,&Cue::glyphFingerprint,&Cue::placementFingerprint,&Cue::contextFingerprint}) {
                Cue changed=stable;
                ++(changed.*member);
                check(stable,changed,false);
            }
            Cue shifted=stable;
            shifted.captionBounds={25,24,41,40};
            check(stable,shifted,false);
            const pl_rect2d invalid[]={{},{24,24,24,40},{24,40,40,24},
                {-1,24,40,40},{24,-1,40,40},{24,24,65,40},{24,24,40,65}};
            for(const auto& bounds:invalid) {
                Cue unsafe=stable;
                unsafe.captionBounds=bounds;
                // Two identical bad rectangles still cannot identify pixels to protect.
                check(unsafe,unsafe,false);
            }
        }
    }
    TEST_METHOD(FilmFiRawSubtitleFallbackRequiresImmutableExactClearEvidence) {
        using Cue=TemporalRenderer::CueMixEvidence;
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="off";settings.filmFi=true;settings.deinterlace="off";
        const Cue clear{Cue::Status::MixClear,0,0,0,1};
        const Cue text{Cue::Status::NativeText,0,7,0,1};
        const Cue changed{Cue::Status::MixClear,0,0,0,2};
        const Cue proofs[]={clear,clear,{},text,text,clear,changed,changed};
        for(uint64_t seq=1;seq<=8;++seq) {
            t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,true,false,
                EOTF::UNKNOWN,ColorSpace::UNKNOWN,true);
            g.Upload(100);
            Assert::IsTrue(t.Capture(g.device->gpu,g.input,seq));
            Assert::IsFalse(t.AnnotateCueMixEvidence(seq,{Cue::Status::Present,1,2,3,1}));
            Assert::IsTrue(t.AnnotateCueMixEvidence(seq,proofs[seq-1]));
            Assert::IsFalse(t.AnnotateCueMixEvidence(seq,clear));
            if(seq>1)Assert::AreEqual(seq==2||seq==8,t.FilmFiPair(seq-2,g.input));
        }
        const auto packet=t.DescribePacket(8);
        t.MarkSubmitted();
        t.Begin(settings,24,60,false,0,1,8,7./24.,false,true,true,
            EOTF::UNKNOWN,ColorSpace::UNKNOWN,false);
        Assert::IsTrue(t.RawSubtitleFallback(),L"Readiness cannot relabel a cadence repeat");
        bool captured=true;
        Assert::IsTrue(t.Capture(g.device->gpu,g.input,8,nullptr,{},&captured));
        Assert::IsFalse(captured);
        Assert::AreEqual(packet.signature,t.DescribePacket(8).signature);
        Assert::IsFalse(t.AnnotateCueMixEvidence(8,clear));
        t.Clear();
        Assert::IsFalse(t.RawSubtitleFallback());
        Assert::IsFalse(t.DescribePacket(8).found);
    }
    TEST_METHOD(SmoothMotionSubtitleReadinessNeverMixesOriginalAndComposedPackets) {
        using Cue=TemporalRenderer::CueMixEvidence;
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        for(uint64_t seq=1;seq<=5;++seq) {
            const bool raw=seq!=2;
            t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,true,false,
                EOTF::UNKNOWN,ColorSpace::UNKNOWN,raw);
            if(raw) {
                g.Upload(seq%2?0:255);
                Assert::IsTrue(t.Capture(g.device->gpu,g.input,seq));
            } else {
                g.UploadComposition(true,0);
                Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,false));
            }
            if(seq!=3)Assert::IsTrue(t.AnnotateCueMixEvidence(seq,{Cue::Status::ConfirmedAbsent,0,0,0,1}));
        }
        for(int i=0;i<4;++i) {
            t.outputPts=(i+.5)/24.;
            Assert::AreEqual(uint64_t(i+1),t.SelectedPacketSequence());
            for(int channel:g.Draw()) {
                if(i==3)Assert::IsTrue(channel>25 && channel<235,L"Clear original pair did not resume blending");
                else Assert::IsTrue(i==1?channel>230:channel<20,L"Mixed across pending or unknown cue");
            }
        }
    }
    TEST_METHOD(FilmFiSchedulesIndependentlyOfSmoothMotionAndSavedMixer) {
        MotionConfig::Settings settings;
        const auto check=[&](double sourceHz,double displayHz,bool film,bool inputInterlaced=false,int order=0) {
            TemporalRenderer t;
            const bool fields=TemporalRenderer::WillDeinterlace(settings,inputInterlaced,order);
            const double nominal=sourceHz*(fields && settings.cadence=="field" ? 2 : 1);
            const bool ordinary=MotionConfig::Mix(settings,nominal,displayHz);
            const bool schedule=film || ordinary;
            Assert::AreEqual(schedule,TemporalRenderer::WillMix(settings,sourceHz,displayHz,inputInterlaced,order));
            t.Begin(settings,sourceHz,displayHz,inputInterlaced,order,1,1,0,false);
            Assert::AreEqual(film,t.FilmFiActive());
            Assert::AreEqual(schedule,t.Mixing());
            Assert::AreEqual(schedule || fields,t.Active());
            if(film) {
                Assert::IsTrue(t.ProgressiveMix() && !t.skipOutput);
                Assert::IsFalse(TemporalRenderer::AllowsSourceReserve(settings,order,sourceHz,displayHz,false));
                Assert::IsTrue(t.MixerParameters()==nullptr,L"FilmFI must not bind a blending filter");
                Assert::IsTrue(t.CompleteSubtitlePreparationMixer()==nullptr);
                Assert::AreEqual(2000./sourceHz,t.DelayMs(),1e-6,L"FilmFI requires exactly two source intervals");
                Assert::AreEqual(displayHz,t.ScheduledOutputRateHz(),1e-6);
                Assert::AreEqual(-2./sourceHz,t.outputs.front(),1e-8);
            } else if(ordinary) {
                const pl_filter_config* saved=nullptr;
                for(auto p=pl_frame_mixers;p->name;++p)if(settings.mixer==p->name)saved=p->filter;
                Assert::IsTrue(t.MixerParameters()==saved,L"Smooth Motion lost the saved filter");
            } else if(!fields) {
                Assert::AreEqual(0.,t.DelayMs());
                Assert::AreEqual(size_t(1),t.outputs.size());
            }
        };
        for(const char* mode:{"off","auto","always"})for(const char* filter:{"oversample","linear","hermite","mitchell_clamp"}) {
            settings.smoothMotion=mode;settings.mixer=filter;
            settings.deinterlace="auto";settings.filmFi=false;
            check(24,60,false);
            settings.filmFi=true;
            Assert::AreEqual(settings.smoothMotion=="always",MotionConfig::Mix(settings,24,48));
            check(23,47,true);
            check(24000./1001,60000./1001,true);
            check(24,48,true);
            check(24,60,true);
            check(25,50,true);
            check(30,60,true);
            check(30,61,true);
            check(22.99,60,false);
            check(30.01,60,false);
            check(24,46.99,false);
            check(24,61.01,false);
            check(24,24,false);
            check(24,60,false,true,1);
            settings.deinterlace="off";
            check(24,60,false,true,1);
            settings.deinterlace="force";
            check(24,60,false,false,1);
            check(30,60,false,false,1);
        }
    }
    // The VSTest payload intentionally has no optional FilmFI provider. At
    // 24 -> 60, the five output ticks for each pair need floors A,A,A,B,B.
    // The newest capture, previous floor and next picture have distinct colors.
    TEST_METHOD(FilmFiMissingProviderKeepsScheduledPicturesAndCaptionsAdvancing) {
        using Evidence=TemporalRenderer::CueMixEvidence;
        for(bool complete:{false,true}) {
            GpuFixture g;
            auto& t=g.temporal;
            MotionConfig::Settings settings;
            settings.smoothMotion="off";settings.mixer="mitchell_clamp";settings.filmFi=true;
            uint64_t ticks=0;
            for(uint64_t seq=1;seq<=26;++seq) {
                t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,complete);
                Assert::IsTrue(t.FilmFiActive() && !t.skipOutput);
                Assert::AreEqual(2000./24,t.DelayMs(),1e-6,L"Extra interpolation buffering");
                const bool caption=complete && seq%4<2;
                std::vector<float> picture(64*64*4);
                for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                    const size_t offset=(y*64+x)*4;
                    picture[offset+seq%3]=1.0f;
                    if(caption && x>=24 && x<40 && y>=24 && y<40)
                        picture[offset]=picture[offset+1]=picture[offset+2]=1.0f;
                    picture[offset+3]=1.0f;
                }
                g.UploadFloatPixels(g.clean,picture);
                if(complete) {
                    Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,caption));
                    Evidence cue{};
                    cue.contextFingerprint=1;
                    if(caption) {
                        cue.status=Evidence::Status::Present;
                        cue.cue=1;cue.glyphFingerprint=2;cue.placementFingerprint=3;
                    } else if(seq%4==2)cue.status=Evidence::Status::ConfirmedAbsent;
                    // Every fourth source deliberately has unknown cue information.
                    Assert::IsTrue(t.AnnotateCueMixEvidence(seq,cue));
                } else Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
                Assert::IsTrue(t.HistoryDepth()<=8);
                if(seq<=2) {
                    auto params=pl_render_fast_params;
                    for(double pts:t.outputs) {
                        t.outputPts=pts;
                        Assert::AreEqual(uint64_t(0),t.SelectedPacketSequence());
                        Assert::IsFalse(t.Render(g.renderer,g.cleanInput,g.output,params));
                    }
                    Assert::AreEqual(uint64_t(0),t.ProcessingSnapshot().sourceRenders);
                    continue;
                }
                for(double pts:t.outputs) {
                    t.outputPts=pts;
                    const uint64_t floor=1+ticks*2/5;
                    Assert::AreEqual(ticks/60.,pts,1e-7);
                    Assert::AreEqual(floor,t.SelectedPacketSequence());
                    Assert::IsTrue(t.CompositionOutputReady());
                    auto params=pl_render_fast_params;
                    Assert::IsTrue(t.Render(g.renderer,g.cleanInput,g.output,params));
                    t.MarkSubmitted();
                    const auto pixels=g.ReadPixels();
                    const bool cueDue=complete && floor%4<2;
                    for(int c=0;c<3;++c) {
                        const bool lit=uint64_t(c)==floor%3;
                        const auto movie=pixels[(4*64+4)*4+c],glyph=pixels[(32*64+32)*4+c];
                        Assert::IsTrue(lit?movie>230:movie<20,L"Fallback selected the wrong movie picture");
                        Assert::IsTrue((lit||cueDue)?glyph>230:glyph<20,L"Caption appeared early or lingered");
                    }
                    Assert::AreEqual(cueDue?floor:uint64_t(0),t.LastSubtitleSequence());
                    RendererHdrStatus hdr;
                    Assert::IsTrue(t.HdrStatusSnapshot(hdr));
                    Assert::AreEqual(floor,hdr.sourceSequence);
                    ++ticks;
                }
            }
            const auto stats=t.ProcessingSnapshot();
            Assert::AreEqual(uint64_t(60),ticks);
            Assert::AreEqual(ticks,stats.outputRenders);
            Assert::IsTrue(stats.sourceRenders>=24 && stats.sourceRenders<=26,
                L"Source processing must follow input cadence even for complete compositions");
            Assert::IsTrue(stats.sourceReuses>=ticks-stats.sourceRenders);

            Assert::AreEqual(uint64_t(48),stats.filmFiFallback);
            Assert::AreEqual(stats.filmFiFallback,stats.filmFiReasons.Total());
            Assert::IsTrue(stats.filmFiFreshSurfaces<=3 && stats.filmFiRecycledSurfaces>=21);
            const auto slowest=t.TakeFilmFiPeak();
            Assert::IsTrue(slowest.selected>0 && slowest.totalMs>0.);
            Assert::AreEqual(0.,t.TakeFilmFiPeak().totalMs);
            Assert::AreEqual(uint64_t(12),stats.filmFiOriginal);
            Assert::AreEqual(uint64_t(0),stats.filmFiGenerated);

            // With Smooth Motion disabled, turning off FilmFI returns to the
            // source clock immediately, with no buffered picture left over.
            settings.filmFi=false;
            t.Begin(settings,24,60,false,0,1,27,26./24,false,complete);
            Assert::IsFalse(t.Active() || t.FilmFiActive());
            Assert::AreEqual(size_t(0),t.HistoryDepth());
            Assert::AreEqual(0.,t.DelayMs());
            Assert::AreEqual(size_t(1),t.outputs.size());
            Assert::AreEqual(26./24,t.outputs.front(),1e-8);

            // Turning Smooth Motion on explicitly still enables its normal
            // linear mix, including the complete-packet path.
            settings.smoothMotion="auto";settings.mixer="linear";
            for(uint64_t seq=28;seq<=29;++seq) {
                t.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,complete);
                Assert::IsTrue(t.Mixing() && !t.FilmFiActive());
                if(seq==28)Assert::AreEqual(size_t(0),t.HistoryDepth());
                g.UploadComposition(seq==29,0);
                if(complete) {
                    Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,false));
                    Evidence cue{};cue.status=Evidence::Status::ConfirmedAbsent;cue.contextFingerprint=1;
                    Assert::IsTrue(t.AnnotateCueMixEvidence(seq,cue));
                } else Assert::IsTrue(t.Capture(g.device->gpu,g.cleanInput,seq));
            }
            t.outputPts=27.5/24;
            for(int channel:g.Draw())Assert::IsTrue(channel>25 && channel<235,
                L"Smooth Motion linear mixing did not resume");
            if(complete)Assert::AreEqual(stats.completeOutputRenders+1,t.ProcessingSnapshot().completeOutputRenders);
        }
    }
    TEST_METHOD(ProcessedSourceIsReusedAcrossOutputsAndInvalidatesForGeometryAndEpoch) {
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.deinterlace="off";g.Upload(128);
        g.temporal.Begin(settings,24,75,false,0,1,1,0,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,1));
        g.temporal.outputPts=0;g.Draw();
        const auto first=g.temporal.ProcessingSnapshot();
        Assert::AreEqual(uint64_t(1),first.sourceRenders);
        g.temporal.outputPts=.005;g.Draw();g.temporal.outputPts=.010;g.Draw();
        const auto repeated=g.temporal.ProcessingSnapshot();
        Assert::AreEqual(first.sourceRenders,repeated.sourceRenders);
        Assert::AreEqual(first.outputRenders+2,repeated.outputRenders);
        auto parameters=pl_render_default_params;
        g.input.crop={4,4,60,60};
        Assert::IsTrue(g.temporal.Render(g.renderer,g.input,g.output,parameters));
        Assert::AreEqual(first.sourceRenders+1,g.temporal.ProcessingSnapshot().sourceRenders);
        Assert::IsTrue(g.temporal.Render(g.renderer,g.input,g.output,parameters,1));
        Assert::AreEqual(first.sourceRenders+2,g.temporal.ProcessingSnapshot().sourceRenders);
    }
    TEST_METHOD(ProfileOverlayStaysInsideCihScreenDuringFallbackZoomAndComposition) {
        for(int path:{0,1,2})for(int crop:{0,1,2}) {
            GpuFixture g;g.Upload(128);g.UploadComposition(false,1);
            g.output.crop=crop==0?pl_rect2df{0,0,64,64}:crop==1?pl_rect2df{0,20,64,52}:pl_rect2df{-10,-10,74,74};
            const auto placement=NativeStatsOverlayPlacement::PlaceProfileTopLeft(
                {g.output.crop.x0,g.output.crop.y0,g.output.crop.x1,g.output.crop.y1},
                {0,0,64,64},{0,20,64,52},24,8,4,4);
            Assert::IsTrue(placement.panel.top>=20 && placement.panel.bottom<=52);
            MotionConfig::Settings settings;settings.smoothMotion="always";settings.deinterlace="off";
            if(path) {
                g.temporal.Begin(settings,24,60,false,0,1,1,0,false,path==2);
                Assert::IsTrue(path==2?g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,1):
                    g.temporal.Capture(g.device->gpu,g.input,1));
                g.temporal.outputPts=0;
            }
            const auto draw=[&] {
                if(path)g.Draw();
                else Assert::IsTrue(pl_render_image(g.renderer,&g.input,&g.output,&pl_render_fast_params));
            };
            draw();const auto beforeMatte=g.Read(16,10),beforePanel=g.Read(16,28);
            pl_overlay_part part{};part.src={24,24,40,40};
            part.dst={placement.panel.left,placement.panel.top,placement.panel.right,placement.panel.bottom};
            pl_overlay overlay{};overlay.tex=g.layer;overlay.mode=PL_OVERLAY_NORMAL;
            overlay.coords=PL_OVERLAY_COORDS_DST_FRAME;overlay.repr=pl_color_repr_rgb;
            overlay.repr.alpha=PL_ALPHA_INDEPENDENT;overlay.color=pl_color_space_srgb;
            overlay.parts=&part;overlay.num_parts=1;g.output.overlays=&overlay;g.output.num_overlays=1;
            draw();const auto red=g.Read(16,28),matte=g.Read(16,10);
            Assert::IsTrue(red[0]>200 && red[2]<20,L"profile banner must render inside the visible CIH screen");
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(matte[c]-beforeMatte[c])<=2,L"profile banner must not paint the masked top area");
            g.UploadComposition(false,2);draw();const auto blue=g.Read(16,28);
            Assert::IsTrue(blue[2]>200 && blue[0]<20,L"shared shader spinner/profile updates must remain live");
            g.output.overlays=nullptr;g.output.num_overlays=0;draw();const auto cleared=g.Read(16,28);
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(cleared[c]-beforePanel[c])<=2,L"expired banner must clear without a retained tile");
        }
    }
    TEST_METHOD(OutputOverlayStaysLiveWhileSourceProcessingIsCached) {
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";settings.deinterlace="off";
        g.Upload(128);g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,75,false,0,1,1,0,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,1));g.temporal.outputPts=0;
        pl_overlay_part part{};part.src={0,0,64,64};part.dst={0,0,64,64};
        pl_overlay overlay{};overlay.tex=g.layer;overlay.mode=PL_OVERLAY_NORMAL;
        overlay.coords=PL_OVERLAY_COORDS_DST_FRAME;overlay.repr=pl_color_repr_rgb;
        overlay.repr.alpha=PL_ALPHA_INDEPENDENT;overlay.color=pl_color_space_srgb;
        overlay.parts=&part;overlay.num_parts=1;g.output.overlays=&overlay;g.output.num_overlays=1;
        const auto red=g.Draw();g.UploadComposition(false,2);const auto blue=g.Draw();
        Assert::IsTrue(red[0]>200&&red[2]<20);
        Assert::IsTrue(blue[2]>200&&blue[0]<20);
        Assert::AreEqual(uint64_t(1),g.temporal.ProcessingSnapshot().sourceRenders);
    }
#if defined(VP_LIBPLACEBO_BETA)
    TEST_METHOD(DispatchTraceReportsUnknownAndSourceOverflow) {
        DeadlineDispatchTrace trace;
        const char* steps[]={"peak detection"};
        pl_shader_info_t shader{};shader.steps=steps;shader.num_steps=1;
        pl_dispatch_info pass{};pass.shader=&shader;pass.last=42;
        pl_render_info info{};info.pass=&pass;info.stage=PL_RENDER_STAGE_FRAME;info.index=0;
        trace.currentSource=77;trace.currentSignature=707;trace.currentInputSignature=708;
        trace.currentField=DeadlineDispatchTrace::ProgressiveField;
        for(unsigned i=0;i<9;++i)DeadlineDispatchTrace::Observe(&trace,&info);
        Assert::AreEqual(9u,trace.frameCount);Assert::AreEqual(1u,trace.frameOverflow);
        Assert::AreEqual(9u,trace.peakCount);Assert::AreEqual(1u,trace.peakOverflow);
        Assert::AreEqual(0u,trace.peakUnknown);
        Assert::AreEqual(uint64_t(77),trace.peakSources[0]);
        Assert::AreEqual(uint64_t(707),trace.peakSignatures[0]);
        Assert::AreEqual(uint64_t(708),trace.peakInputSignatures[0]);
        Assert::AreEqual(DeadlineDispatchTrace::ProgressiveField,trace.peakFields[0]);
        Assert::AreEqual(uint64_t(707),trace.frameSignatures[0]);
        Assert::AreEqual(uint64_t(708),trace.frameInputSignatures[0]);
        Assert::AreEqual(DeadlineDispatchTrace::ProgressiveField,trace.frameFields[0]);
        Assert::AreEqual(uint64_t(42),trace.peakLatestAvailableNs);
        DeadlineDispatchTrace::Observe(&trace,nullptr);
        Assert::AreEqual(1u,trace.missingInfo);
        DeadlineDispatchTrace nested;
        DeadlineDispatchTrace::SourceTag outer{&nested,10,100,101,0},inner{&nested,20,200,201,1};
        pl_frame first{},second{};first.user_data=&outer;second.user_data=&inner;
        Assert::IsTrue(DeadlineDispatchTrace::SourceTag::Acquire(nullptr,&first));
        Assert::IsTrue(DeadlineDispatchTrace::SourceTag::Acquire(nullptr,&second));
        DeadlineDispatchTrace::Observe(&nested,&info);
        Assert::AreEqual(uint64_t(20),nested.peakSources[0]);
        Assert::AreEqual(uint64_t(200),nested.peakSignatures[0]);
        Assert::AreEqual(uint64_t(201),nested.peakInputSignatures[0]);
        Assert::AreEqual(1,nested.peakFields[0]);
        DeadlineDispatchTrace::SourceTag::Release(nullptr,&second);
        DeadlineDispatchTrace::Observe(&nested,&info);
        Assert::AreEqual(uint64_t(10),nested.peakSources[1]);
        Assert::AreEqual(uint64_t(100),nested.peakSignatures[1]);
        Assert::AreEqual(uint64_t(101),nested.peakInputSignatures[1]);
        Assert::AreEqual(0,nested.peakFields[1]);
        DeadlineDispatchTrace::SourceTag::Release(nullptr,&first);
        DeadlineDispatchTrace::Observe(&nested,&info);
        Assert::AreEqual(1u,nested.peakUnknown);
        Assert::AreEqual(uint64_t(0),nested.peakSignatures[2]);
        Assert::AreEqual(uint64_t(0),nested.peakInputSignatures[2]);
        Assert::AreEqual(DeadlineDispatchTrace::UnknownField,nested.peakFields[2]);
        // Invalid callback order must never be attributed to a source.
        Assert::IsTrue(DeadlineDispatchTrace::SourceTag::Acquire(nullptr,&first));
        Assert::IsTrue(DeadlineDispatchTrace::SourceTag::Acquire(nullptr,&second));
        DeadlineDispatchTrace::SourceTag::Release(nullptr,&first);
        DeadlineDispatchTrace::Observe(&nested,&info);
        Assert::AreEqual(1u,nested.tagMismatch);
        Assert::AreEqual(2u,nested.peakUnknown);
        for(int i=0;i<9;++i)nested.AddCandidate(uint64_t(i+1));
        Assert::AreEqual(size_t(8),nested.candidateCount);
        Assert::AreEqual(1u,nested.candidateOverflow);
        for(uint64_t i=0;i<9;++i)
            nested.AddCandidateDetail(i+1,i+100,i+200,i+300,DeadlineDispatchTrace::ProgressiveField,
                double(i)/10.0,i==1?DeadlineDispatchTrace::CandidateStatus::IncompatibleGeometry:
                DeadlineDispatchTrace::CandidateStatus::Admitted);
        Assert::AreEqual(size_t(8),nested.candidateDetailCount);
        Assert::AreEqual(1u,nested.candidateDetailOverflow);
        Assert::AreEqual(uint64_t(2),nested.candidateDetails[1].source);
        Assert::AreEqual(uint64_t(101),nested.candidateDetails[1].packetSignature);
        Assert::AreEqual(uint64_t(201),nested.candidateDetails[1].inputSignature);
        Assert::AreEqual(uint64_t(301),nested.candidateDetails[1].mixSignature);
        Assert::IsTrue(nested.candidateDetails[1].status==DeadlineDispatchTrace::CandidateStatus::IncompatibleGeometry);
        TemporalRenderer empty;
        Assert::IsFalse(empty.DescribePacket(1).found);
    }
    TEST_METHOD(FilmFiMoviePrimesCompletePicturesAcrossCueChangesWithoutMixingThem) {
        using Cue=TemporalRenderer::CueMixEvidence;
        using Guard=TemporalRenderer::FilmFiGuard;
        GpuFixture g;
        auto& t=g.temporal;
        MotionConfig::Settings settings;
        settings.smoothMotion="off";settings.filmFi=true;settings.deinterlace="off";
        const Cue text{Cue::Status::Present,7,101,201,301,{24,24,40,40}};
        const Cue clear{Cue::Status::ConfirmedAbsent,0,0,0,301};
        auto next=text;++next.cue;++next.glyphFingerprint;
        TemporalRenderer::PresentationGeometry movie{};
        movie.valid=movie.cleaned=true;movie.outputContract=99;
        movie.sourceCrop=movie.familyBase={0,0,64,64};
        const auto check=[&](Cue a,Cue b,Cue c,bool lookup,bool dispatch,size_t ahead,
                             bool warped=false,bool cropChange=false,bool clean=true) {
            t.ResetHistoryAfterSourceGap();
            const Cue cues[]={a,b,c};
            for(uint64_t seq=1;seq<=3;++seq) {
                const auto& cue=cues[seq-1];
                const bool caption=cue.status==Cue::Status::Present;
                g.UploadComposition(caption,0);
                const double hz=settings.filmFiSports?60000./1001.:24000./1001.;
                t.Begin(settings,hz,60000./1001.,false,0,1,seq,(seq-1)/hz,false,true);
                Assert::IsTrue(t.CaptureCompleteComposition(g.device->gpu,g.cleanInput,seq,caption));
                Assert::IsTrue(t.AnnotateCueMixEvidence(seq,cue));
                auto geometry=movie;
                if(cropChange && seq==3)geometry.sourceCrop.y0=1;
                if(!clean && seq==3)geometry.cleaned=false;
                Assert::IsTrue(t.AnnotatePresentation(seq,geometry));
            }
            const auto first=t.CheckFilmFiPair(0,g.cleanInput);
            const auto plan=t.PlanFilmFiPreparation(0,g.cleanInput,first,!warped);
            Assert::AreEqual(lookup,first==Guard::Clear);
            Assert::AreEqual(ahead,plan.ahead);
            Assert::AreEqual(dispatch,plan.dispatch);
            Assert::AreEqual(uint64_t(1),t.SelectedPacketSequence());
        };
        check(clear,text,text,false,true,2);
        check(text,clear,clear,false,true,2);
        check(text,text,next,true,false,2);
        check(text,next,clear,false,false,2);
        check(text,text,text,true,true,2);
        check(clear,{},text,false,false,0);
        check(text,text,{},true,false,1);
        auto reset=next;++reset.contextFingerprint;
        check(text,text,reset,true,false,1);
        check(text,text,next,true,false,1,true);
        check(text,text,next,true,false,1,false,true);
        check(text,text,next,true,false,1,false,false,false);
        settings.filmFiSports=true;settings.filmFiSportsFps=60;settings.filmFiSportsMode="native_five_adaptive";
        check(clear,text,text,false,false,0);
    }
    TEST_METHOD(FilmFiPeakDetectionRunsOnlyOncePerSourceForFiveOutputTicks) {
        for(bool complete:{false,true}) {
            GpuFixture g;
            MotionConfig::Settings settings;
            settings.smoothMotion="off";settings.mixer="mitchell_clamp";settings.filmFi=true;
            auto source=g.cleanInput;
            source.color=pl_color_space_hdr10;
            for(uint64_t seq=1;seq<=2;++seq) {
                g.UploadComposition(false,0);
                g.temporal.Begin(settings,24,60,false,0,1,seq,(seq-1)/24.,false,complete);
                Assert::IsTrue(g.temporal.FilmFiActive());
                Assert::AreEqual(2000./24,g.temporal.DelayMs(),1e-6);
                if(complete) {
                    Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,source,seq,false));
                    TemporalRenderer::CueMixEvidence cue{};
                    cue.status=TemporalRenderer::CueMixEvidence::Status::ConfirmedAbsent;
                    cue.contextFingerprint=1;
                    Assert::IsTrue(g.temporal.AnnotateCueMixEvidence(seq,cue));
                } else Assert::IsTrue(g.temporal.Capture(g.device->gpu,source,seq));
            }
            auto params=pl_render_default_params;
            params.deband_params=nullptr;
            params.dither_params=nullptr;
            params.peak_detect_params=&pl_peak_detect_high_quality_params;
            params.info_callback=DeadlineDispatchTrace::Observe;
            unsigned peaks[3]{};
            for(int tick=0;tick<5;++tick) {
                DeadlineDispatchTrace trace;
                params.info_priv=&trace;
                g.temporal.outputPts=tick/60.;
                Assert::IsTrue(g.temporal.Render(g.renderer,source,g.output,params,1,&trace));
                Assert::AreEqual(0u,trace.peakUnknown);
                Assert::IsTrue(trace.peakCount<=2);
                for(unsigned i=0;i<trace.peakCount;++i) {
                    const uint64_t seq=trace.peakSources[i];
                    Assert::IsTrue(seq==1||seq==2);
                    ++peaks[seq];
                }
                RendererHdrStatus hdr;
                Assert::IsTrue(g.temporal.HdrStatusSnapshot(hdr) && !hdr.detectedFromMix);
                Assert::AreEqual(uint64_t(tick<3?1:2),hdr.sourceSequence);
            }
            Assert::AreEqual(1u,peaks[1]);Assert::AreEqual(1u,peaks[2]);
            Assert::AreEqual(uint64_t(2),g.temporal.ProcessingSnapshot().sourceRenders);
            Assert::AreEqual(uint64_t(5),g.temporal.ProcessingSnapshot().outputRenders);
        }
    }
    TEST_METHOD(PeakDispatchTraceIdentifiesSourceAndCacheReuse) {
        for (const bool complete : {false,true}) {
            GpuFixture g;
            MotionConfig::Settings settings;
            settings.smoothMotion="always";
            settings.mixer="linear";
            settings.deinterlace="off";
            auto source=g.cleanInput;
            source.color=pl_color_space_hdr10;
            for (uint64_t sequence=1;sequence<=2;++sequence) {
                g.UploadComposition(false,0);
                g.temporal.Begin(settings,24,60,false,0,1,sequence,double(sequence-1)/24,false,complete);
                Assert::IsTrue(complete?
                    g.temporal.CaptureCompleteComposition(g.device->gpu,source,sequence,false):
                    g.temporal.Capture(g.device->gpu,source,sequence));
                if (complete) {
                    // UploadComposition(false,0) supplies two glyph-free inputs.
                    // Unknown cue evidence intentionally prevents cross-frame mixing.
                    TemporalRenderer::CueMixEvidence evidence{};
                    evidence.status=TemporalRenderer::CueMixEvidence::Status::ConfirmedAbsent;
                    evidence.contextFingerprint=1;
                    Assert::IsTrue(g.temporal.AnnotateCueMixEvidence(sequence,evidence));
                }
            }
            auto params=pl_render_default_params;
            params.deband_params=nullptr;
            params.dither_params=nullptr;
            params.peak_detect_params=&pl_peak_detect_high_quality_params;
            unsigned chained=0;
            DeadlineDispatchTrace fresh;
            fresh.downstream=[](void* value,const pl_render_info*) { ++*static_cast<unsigned*>(value); };
            fresh.downstreamData=&chained;
            params.info_callback=DeadlineDispatchTrace::Observe;
            params.info_priv=&fresh;
            g.temporal.outputPts=.5/24;
            Assert::IsTrue(g.temporal.Render(g.renderer,source,g.output,params,1,&fresh));
            Assert::AreEqual(2u,fresh.peakCount,L"Both new contributors should dispatch HDR peak detection");
            Assert::AreEqual(uint64_t(1),fresh.peakSources[0]);
            Assert::AreEqual(uint64_t(2),fresh.peakSources[1]);
            Assert::AreEqual(0u,fresh.peakUnknown);
            Assert::AreEqual(0u,fresh.tagMismatch);
            Assert::AreEqual(size_t(2),fresh.candidateCount);
            Assert::AreEqual(size_t(2),fresh.candidateDetailCount);
            for(size_t i=0;i<2;++i) {
                Assert::AreEqual(uint64_t(i+1),fresh.candidateDetails[i].source);
                Assert::AreEqual(DeadlineDispatchTrace::ProgressiveField,fresh.candidateDetails[i].field);
                Assert::IsTrue(fresh.candidateDetails[i].packetSignature!=0);
                Assert::AreEqual(fresh.candidateDetails[i].packetSignature,fresh.peakSignatures[i]);
                Assert::AreEqual(fresh.candidateDetails[i].inputSignature,fresh.peakInputSignatures[i]);
                Assert::AreEqual(DeadlineDispatchTrace::ProgressiveField,fresh.peakFields[i]);
                Assert::IsTrue(fresh.candidateDetails[i].status==DeadlineDispatchTrace::CandidateStatus::Admitted);
            }
            if(complete) {
                Assert::AreEqual(2u,fresh.candidateTagged);
                Assert::AreEqual(0u,fresh.candidateUntagged);
            }
            Assert::IsTrue(chained>0 && chained==fresh.callbackCount,L"Existing callback was not chained");
            const auto instrumentedPixel=g.Read(32,32);
            DeadlineDispatchTrace reused;
            params.info_priv=&reused;
            Assert::IsTrue(g.temporal.Render(g.renderer,source,g.output,params,1,&reused));
            Assert::AreEqual(0u,reused.peakCount,L"Reused contributors dispatched HDR peak detection again");
            params.info_callback=nullptr;
            params.info_priv=nullptr;
            Assert::IsTrue(g.temporal.Render(g.renderer,source,g.output,params,1));
            Assert::IsTrue(instrumentedPixel==g.Read(32,32),L"Tracing changed rendered pixels");
        }
    }
#endif
    TEST_METHOD(HdrToneMappedSourceIsReusedAtOutputRate) {
        GpuFixture g;g.CreateP010AlternatingChroma();
        MotionConfig::Settings settings;settings.smoothMotion="always";settings.deinterlace="off";
        g.temporal.Begin(settings,24,75,false,0,1,1,0,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.p010Input,1));
        auto params=pl_render_default_params;
        auto tone=pl_color_map_default_params;params.color_map_params=&tone;
        g.temporal.outputPts=0;
        Assert::IsTrue(g.temporal.Render(g.renderer,g.p010Input,g.output,params));
        const auto first=g.Read(32,32);
        for(int i=1;i<4;++i) {
            g.temporal.outputPts=i*.005;
            Assert::IsTrue(g.temporal.Render(g.renderer,g.p010Input,g.output,params));
            const auto repeated=g.Read(32,32);
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(first[c]-repeated[c])<=2);
        }
        Assert::AreEqual(uint64_t(1),g.temporal.ProcessingSnapshot().sourceRenders);
        Assert::AreEqual(uint64_t(4),g.temporal.ProcessingSnapshot().outputRenders);
        g.output.color.transfer=PL_COLOR_TRC_GAMMA22;
        Assert::IsTrue(g.temporal.Render(g.renderer,g.p010Input,g.output,params));
        Assert::AreEqual(uint64_t(2),g.temporal.ProcessingSnapshot().sourceRenders);
    }
    TEST_METHOD(ExplicitCadenceRepeatReusesSubmittedPixelsAndLeavesNextTickUnchanged) {
        for (bool fields : {false,true}) {
            GpuFixture g;
            MotionConfig::Settings settings;settings.smoothMotion="always";
            settings.deinterlace=fields?"force":"off";settings.fieldOrder="top";
            settings.algorithm="bob";
            TemporalRenderer control;
            for(uint64_t i=1;i<=6;++i) {
                const double pts=double(i-1)/24;
                g.temporal.Begin(settings,24,60,fields,1,1,i,pts,false);
                control.Begin(settings,24,60,fields,1,1,i,pts,false);
                g.Upload(int(i*25));
                Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i));
            }
            g.temporal.outputPts=g.temporal.outputs.back();
            const auto before=g.Draw();g.temporal.MarkSubmitted();
            const auto pts=g.temporal.outputPts;
            const auto selected=g.temporal.SelectedPacketSequence();
            const auto depth=g.temporal.HistoryDepth();
            g.temporal.Begin(settings,24,60,fields,1,1,6,5./24,false,false,true);
            Assert::AreEqual(size_t(1),g.temporal.outputs.size());
            Assert::AreEqual(pts,g.temporal.outputPts,1e-10);
            Assert::AreEqual(selected,g.temporal.SelectedPacketSequence());
            Assert::AreEqual(depth,g.temporal.HistoryDepth());
            const auto repeated=g.Draw();
            for(int c=0;c<3;++c)Assert::AreEqual(before[c],repeated[c]);
            g.temporal.Begin(settings,24,60,fields,1,1,7,6./24,false);
            control.Begin(settings,24,60,fields,1,1,7,6./24,false);
            Assert::AreEqual(control.outputs.size(),g.temporal.outputs.size());
            for(size_t i=0;i<control.outputs.size();++i)
                Assert::AreEqual(control.outputs[i],g.temporal.outputs[i],1e-10);
            g.temporal.Begin(settings,24,60,fields,1,2,7,6./24,false,false,true);
            Assert::AreEqual(size_t(0),g.temporal.HistoryDepth(),L"A repeat must not cross a source generation.");
        }
    }
    TEST_METHOD(ExactDiscontinuityEventRepeatKeepsSubmittedPacketAndClock) {
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.deinterlace="off";settings.mixer="oversample";
        TemporalRenderer control;
        g.temporal.Begin(settings,24,60,false,0,1,1,0,true,true);
        control.Begin(settings,24,60,false,0,1,1,0,true,true);
        g.UploadComposition(false,1);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,{24,24,40,40}));
        g.temporal.outputPts=0;
        const auto before=g.Draw();g.temporal.MarkSubmitted();
        const auto stats=g.temporal.ProcessingSnapshot();
        for(int repeat=0;repeat<8;++repeat) {
            g.temporal.Begin(settings,24,60,false,0,1,1,0,true,true,true);
            Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
            Assert::AreEqual(size_t(1),g.temporal.outputs.size());
            Assert::AreEqual(0.0,g.temporal.outputPts,1e-10);
            Assert::AreEqual(uint64_t(1),g.temporal.SelectedPacketSequence());
            const auto output=g.Draw();g.temporal.MarkSubmitted();
            for(int c=0;c<3;++c)Assert::AreEqual(before[c],output[c]);
        }
        Assert::AreEqual(stats.sourceRendererCreations,g.temporal.ProcessingSnapshot().sourceRendererCreations);
        Assert::AreEqual(stats.sourceRenders,g.temporal.ProcessingSnapshot().sourceRenders);
        g.temporal.Begin(settings,24,60,false,0,1,2,1./24,false,true);
        control.Begin(settings,24,60,false,0,1,2,1./24,false,true);
        Assert::AreEqual(control.outputs.size(),g.temporal.outputs.size());
        for(size_t i=0;i<control.outputs.size();++i)
            Assert::AreEqual(control.outputs[i],g.temporal.outputs[i],1e-10);
        for(int fault=0;fault<5;++fault) {
            GpuFixture reset;
            const bool originalEvent=fault!=0;
            reset.temporal.Begin(settings,24,60,false,0,1,1,0,originalEvent,true);
            reset.UploadComposition(false,1);
            Assert::IsTrue(reset.temporal.CaptureComposition(reset.device->gpu,reset.cleanInput,reset.layer,1,{24,24,40,40}));
            reset.temporal.Begin(settings,24,60,false,0,fault==4?2:1,fault==2?2:1,
                fault==3?1./24:0,fault==1?false:true,true,true);
            Assert::AreEqual(size_t(0),reset.temporal.HistoryDepth(),
                L"Changed event, source, PTS or epoch must keep the original reset behavior");
        }
    }
    TEST_METHOD(ExplicitRepeatKeepsTheSelectedCueInsteadOfTheNewestSourceCue) {
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.deinterlace="off";settings.mixer="linear";
        for(uint64_t i=1;i<=6;++i) {
            g.temporal.Begin(settings,24,60,false,0,1,i,double(i-1)/24,false,true);
            g.UploadComposition(false,i==6?2:1);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,i,{24,24,40,40}));
        }
        g.temporal.outputPts=g.temporal.outputs.back();
        const auto first=g.Draw();g.temporal.MarkSubmitted();
        const uint64_t cue=g.temporal.LastSubtitleSequence();
        Assert::IsTrue(cue>0 && cue<6);
        Assert::IsTrue(first[0]>230 && first[2]<20);
        g.temporal.Begin(settings,24,60,false,0,1,6,5./24,false,true,true);
        const auto repeat=g.Draw();
        Assert::AreEqual(cue,g.temporal.LastSubtitleSequence());
        for(int c=0;c<3;++c)Assert::AreEqual(first[c],repeat[c]);
    }
    TEST_METHOD(UnsubmittedWarmupRepeatCannotCreateOutputOrEraseHistory) {
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false);
        g.Upload(80);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,1));
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,false,true);
        Assert::IsTrue(g.temporal.skipOutput);Assert::IsTrue(g.temporal.outputs.empty());
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        // An unmarked duplicate retains the original discontinuity behavior.
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false);
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
    }
    TEST_METHOD(OptionalAnalysisUsesObservedPhaseWithoutMovingMediaClock) {
        PresentationAnalysisBudget budget;
        budget.Observe(7,1000000,1001000,1000000,60,true,1);
        auto early=budget.Begin(7,1001000,1000000,false,false);
        Assert::IsTrue(early.phaseKnown);Assert::AreEqual(2.0,early.allowanceMs,1e-6);
        auto late=budget.Begin(7,1015000,1000000,false,false);
        Assert::IsTrue(late.phaseKnown);Assert::AreEqual(int64_t(0),late.deadlineQpc);
        Assert::AreEqual(int64_t(1003000),early.deadlineQpc,L"A work ticket cannot roll its deadline forward.");
        Assert::AreEqual(int64_t(0),budget.Begin(7,1001000,1000000,true,false).deadlineQpc);
        Assert::AreEqual(int64_t(0),budget.Begin(7,1001000,1000000,false,true).deadlineQpc);
        Assert::IsFalse(budget.Begin(8,1001000,1000000,false,false).phaseKnown);
        Assert::IsFalse(budget.Begin(7,1300000,1000000,false,false).phaseKnown);
        budget.Observe(7,1016667,1017000,1000000,60,false,1);
        Assert::IsFalse(budget.Begin(7,1018000,1000000,false,false).phaseKnown);
        Assert::AreEqual(int64_t(0),budget.Begin(7,1018000,0,false,false).deadlineQpc);
        budget.Observe(7,1033334,1034000,1000000,60,true,14);
        Assert::AreEqual(int64_t(0),budget.Begin(7,1034000,1000000,false,false).deadlineQpc,
            L"Live analysis and upload preparation must be reserved alongside rendering, leaving no optional work on a busy output.");
    }
    TEST_METHOD(OptionalAnalysisTargetsOnlyReachableDisplayBoundary) {
        constexpr int64_t qpc=1000000;
        PresentationAnalysisBudget slowDisplay;
        // 23.976 Hz: a 12 ms mandatory stage cannot reach a boundary 0.7 ms away.
        slowDisplay.Observe(9,qpc,qpc+41000,qpc,23.976,true,12);
        const auto nearBoundary=slowDisplay.Begin(9,qpc+41000,qpc,false,false);
        Assert::IsTrue(nearBoundary.phaseKnown);
        Assert::IsTrue(nearBoundary.skippedBoundary);
        Assert::IsTrue(nearBoundary.nextBoundaryLeadMs<1.0);
        Assert::AreEqual(12.0,nearBoundary.mandatoryMs,1e-9);
        Assert::AreEqual(15.0,nearBoundary.reserveMs,1e-9);
        Assert::IsTrue(nearBoundary.targetLeadMs>40.0);
        Assert::AreEqual(2.0,nearBoundary.allowanceMs,1e-9);
        Assert::AreEqual(qpc+43000,nearBoundary.deadlineQpc);
        // The issued ticket is immutable even if a later observation changes phase.
        slowDisplay.Observe(9,qpc+41708,qpc+41800,qpc,23.976,true,1);
        Assert::AreEqual(qpc+43000,nearBoundary.deadlineQpc);

        PresentationAnalysisBudget fastDisplay;
        fastDisplay.Observe(10,qpc,qpc+1000,qpc,60,true,1);
        const auto early=fastDisplay.Begin(10,qpc+1000,qpc,false,false);
        Assert::IsTrue(early.phaseKnown);
        Assert::IsFalse(early.skippedBoundary);
        Assert::AreEqual(2.0,early.allowanceMs,1e-9);
        Assert::AreEqual(qpc+3000,early.deadlineQpc);
        const auto late=fastDisplay.Begin(10,qpc+15000,qpc,false,false);
        Assert::IsTrue(late.phaseKnown);
        Assert::IsFalse(late.skippedBoundary,
            L"A safety reserve alone cannot move the target past vblank");
        Assert::AreEqual(int64_t(0),late.deadlineQpc);
        Assert::AreEqual(0.0,late.allowanceMs,1e-9);
        fastDisplay.Observe(10,qpc+33334,qpc+34000,qpc,60,true,14);
        const auto busy=fastDisplay.Begin(10,qpc+34000,qpc,false,false);
        Assert::IsFalse(busy.skippedBoundary);
        Assert::AreEqual(int64_t(0),busy.deadlineQpc,
            L"Reserve blocking optional work must not roll an otherwise reachable frame");
        fastDisplay.Observe(10,qpc+50000,qpc+50500,qpc,60,true,20);
        const auto overloaded=fastDisplay.Begin(10,qpc+50500,qpc,false,false);
        Assert::AreEqual(int64_t(0),overloaded.deadlineQpc);
        Assert::IsFalse(overloaded.skippedBoundary,
            L"Mandatory work longer than a display period cannot fund optional proof");
        Assert::AreEqual(int64_t(0),fastDisplay.Begin(10,qpc+50500,qpc,true,false).deadlineQpc);
        Assert::AreEqual(int64_t(0),fastDisplay.Begin(10,qpc+50500,qpc,false,true).deadlineQpc);
        const auto stale=fastDisplay.Begin(10,qpc+300000,qpc,false,false);
        Assert::IsFalse(stale.phaseKnown);
        Assert::AreEqual(1.0,stale.allowanceMs,1e-9);
        const auto otherGeneration=fastDisplay.Begin(11,qpc+50500,qpc,false,false);
        Assert::IsFalse(otherGeneration.phaseKnown);
        Assert::AreEqual(1.0,otherGeneration.allowanceMs,1e-9);
    }
    TEST_METHOD(OptionalWorkerOwnsPixelsAndNeverWaitsForAnActiveScan) {
        OptionalAnalysisWorker<int,1> worker;
        auto first=std::make_shared<OptionalAnalysisWorker<int,1>::Slot>();
        auto second=std::make_shared<OptionalAnalysisWorker<int,1>::Slot>();
        auto third=std::make_shared<OptionalAnalysisWorker<int,1>::Slot>();
        std::promise<void> entered,release;
        auto gate=release.get_future().share();
        struct Release { std::promise<void>& p; OptionalAnalysisWorker<int,1>& worker; bool done=false;
            void Open(){if(!done){p.set_value();done=true;}}~Release(){Open();worker.Stop();} } guard{release,worker};
        auto pixels=std::make_shared<int>(73);std::weak_ptr<int> lifetime=pixels;
        Assert::IsTrue(worker.Submit(first,1,10,10,[pixels,gate,&entered]{entered.set_value();gate.wait();return *pixels;}));
        Assert::IsTrue(entered.get_future().wait_for(std::chrono::seconds(5))==std::future_status::ready);
        pixels.reset();Assert::IsFalse(lifetime.expired());
        Assert::IsTrue(worker.Submit(second,1,11,10,[]{return 11;}));
        Assert::IsFalse(worker.Submit(third,1,12,10,[]{return 12;}));
        Assert::IsFalse(worker.Submit(first,1,10,10,[]{return 99;}));
        Assert::IsTrue(worker.Submit(third,2,20,20,[]{return 20;}));
        Assert::IsFalse(second->pending.load(),L"A new generation must cancel queued old measurements.");
        Assert::IsTrue(OptionalAnalysisWorker<int,1>::Ready(second)==nullptr);
        Assert::IsTrue(OptionalAnalysisWorker<int,1>::Ready(first)==nullptr);
        const auto busy=worker.Snapshot();
        Assert::AreEqual(uint64_t(3),busy.submitted);Assert::AreEqual(uint64_t(0),busy.completed);
        Assert::AreEqual(uint64_t(1),busy.cancelled);Assert::AreEqual(uint64_t(1),busy.full);
        Assert::AreEqual(uint64_t(1),busy.duplicate);Assert::AreEqual(uint64_t(1),busy.queued);
        Assert::AreEqual(uint64_t(1),busy.queueHighWater);
        guard.Open();worker.Stop();
        const auto finished=worker.Snapshot();
        Assert::AreEqual(finished.submitted,finished.completed+finished.cancelled);
        Assert::AreEqual(uint64_t(0),finished.queued);Assert::AreEqual(uint64_t(0),finished.activeAgeUs);
        Assert::AreEqual(finished.completed,finished.cpuSamples);
        Assert::IsTrue(finished.wallUs>=finished.wallPeakUs);
        const auto ready=OptionalAnalysisWorker<int,1>::Ready(first);
        Assert::IsTrue(ready!=nullptr);Assert::AreEqual(73,*ready);
        Assert::IsTrue(lifetime.expired());Assert::IsFalse(first->pending.load());
        Assert::IsFalse(second->pending.load());Assert::IsFalse(third->pending.load());
    }
    TEST_METHOD(AnalysisPerformanceSeparatesSourceBudgetFromDisplayInterval) {
        AnalysisPerformanceWindow p;
        p.Submission(20,18,5,24,60);
        Assert::AreEqual(uint64_t(0),p.sourceOverruns);
        Assert::AreEqual(uint64_t(1),p.displayOverruns);
        p.Submission(43,40,0,24,60);
        Assert::AreEqual(uint64_t(1),p.sourceOverruns);
        Assert::AreEqual(uint64_t(2),p.displayOverruns);
        Assert::AreEqual(31.5,p.active.Average(),1e-9);
        Assert::AreEqual(43.,p.active.peak,1e-9);
        Assert::AreEqual(5.,p.swap.peak,1e-9);
        p.Submission(100,100,0,0,0);
        Assert::AreEqual(uint64_t(1),p.sourceOverruns,L"Unknown rates cannot imply a missed deadline.");
    }
    TEST_METHOD(AnalysisPerformanceRecordsSkippedAndOverBudgetPreviewIndependently) {
        AnalysisPerformanceWindow p;
        p.Preview(false,false,false,0,0);
        p.Preview(true,false,false,1.3,.3);
        p.Preview(true,true,true,.2,0);
        Assert::AreEqual(uint64_t(2),p.attempts);Assert::AreEqual(uint64_t(1),p.skipped);
        Assert::AreEqual(uint64_t(1),p.completed);Assert::AreEqual(uint64_t(1),p.phaseKnown);
        Assert::AreEqual(uint64_t(1),p.deadlineOverruns);
        Assert::AreEqual(.3,p.deadlineOverrunPeakMs,1e-9);
        Assert::AreEqual(.75,p.preview.Average(),1e-9);
        p={};Assert::AreEqual(uint64_t(0),p.attempts);Assert::AreEqual(0.,p.preview.peak);
    }
    TEST_METHOD(OptionalWorkerFailureIsVisibleWithoutInventingEvidence) {
        OptionalAnalysisWorker<int> worker;auto slot=std::make_shared<OptionalAnalysisWorker<int>::Slot>();
        std::promise<void> started;auto entered=started.get_future();
        Assert::IsTrue(worker.Submit(slot,1,1,1,[&]() -> int {started.set_value();throw std::runtime_error("measurement unavailable");}));
        Assert::IsTrue(entered.wait_for(std::chrono::seconds(5))==std::future_status::ready);
        worker.Stop();const auto metrics=worker.Snapshot();
        Assert::AreEqual(uint64_t(1),metrics.completed);Assert::AreEqual(uint64_t(1),metrics.failed);
        Assert::IsFalse(slot->pending.load());Assert::IsTrue(worker.Ready(slot)==nullptr);
    }
    TEST_METHOD(OptionalLookaheadUsesReadyHeadWithoutBridgingMissingFrames) {
        OptionalAnalysisPrefix prefix;
        Assert::IsTrue(prefix.Admit(0,true));Assert::IsTrue(prefix.Admit(1,true));
        Assert::IsFalse(prefix.Admit(2,false));Assert::IsFalse(prefix.Admit(3,true));
        Assert::AreEqual(size_t(2),prefix.Size(),L"One future frame is ready; a later tail cannot extend the proof.");
        OptionalAnalysisPrefix noHead;
        Assert::IsFalse(noHead.Admit(0,false));Assert::IsFalse(noHead.Admit(1,true));
        Assert::AreEqual(size_t(0),noHead.Size());
        OptionalAnalysisPrefix gap;
        Assert::IsTrue(gap.Admit(0,true));Assert::IsFalse(gap.Admit(2,true));
        Assert::AreEqual(size_t(1),gap.Size());
    }
    TEST_METHOD(PrimedArMeasurementsKeepExactReadyPrefixAndSourceOwnership) {
        struct Measurement { uint64_t domain=0; int pixel=0; };
        using Worker=OptionalAnalysisWorker<Measurement,1>;
        Worker worker;
        auto head=std::make_shared<Worker::Slot>();
        auto future=std::make_shared<Worker::Slot>();
        auto beyond=std::make_shared<Worker::Slot>();
        std::promise<void> entered,release,secondCompleted;
        auto releaseGate=release.get_future().share();
        auto secondDone=secondCompleted.get_future();
        struct Finish { std::promise<void>& release; Worker& worker; bool opened=false;
            void Open(){if(!opened){release.set_value();opened=true;}}
            ~Finish(){Open();worker.Stop();}
        } finish{release,worker};
        auto ownedPixels=std::make_shared<int>(73);
        std::weak_ptr<int> lifetime=ownedPixels;
        Assert::IsTrue(worker.Submit(head,2,40,40,[ownedPixels,releaseGate,&entered] {
            entered.set_value();releaseGate.wait();return Measurement{7,*ownedPixels};
        }));
        Assert::IsTrue(entered.get_future().wait_for(std::chrono::seconds(5))==
            std::future_status::ready);
        Assert::IsTrue(worker.Submit(future,2,41,40,[&secondCompleted] {
            secondCompleted.set_value();return Measurement{7,74};
        }));
        Assert::IsFalse(worker.Submit(head,2,40,40,[]{return Measurement{7,99};}),
            L"Priming the same source twice must not enqueue another scan");
        Assert::IsFalse(worker.Submit(beyond,2,42,40,[]{return Measurement{7,75};}),
            L"Bounded future work must not evict the current source");
        ownedPixels.reset();
        Assert::IsFalse(lifetime.expired(),L"Worker owns the exact queued source pixels");
        OptionalAnalysisPrefix pendingHead;
        Assert::IsFalse(pendingHead.Admit(0,Worker::Ready(head)!=nullptr));
        Assert::IsFalse(pendingHead.Admit(1,true),L"A ready future cannot bridge a pending head");
        Assert::AreEqual(size_t(0),pendingHead.Size());
        finish.Open();
        Assert::IsTrue(secondDone.wait_for(std::chrono::seconds(5))==std::future_status::ready);
        worker.Stop();
        const auto headResult=Worker::Ready(head),futureResult=Worker::Ready(future);
        Assert::IsTrue(headResult!=nullptr && futureResult!=nullptr);
        Assert::AreEqual(uint64_t(7),headResult->domain);
        Assert::AreEqual(73,headResult->pixel);
        Assert::AreEqual(74,futureResult->pixel);
        OptionalAnalysisPrefix readyPrefix;
        Assert::IsTrue(readyPrefix.Admit(0,headResult->domain==7));
        Assert::IsTrue(readyPrefix.Admit(1,futureResult->domain==7));
        Assert::AreEqual(size_t(2),readyPrefix.Size());
        OptionalAnalysisPrefix wrongDomain;
        Assert::IsFalse(wrongDomain.Admit(0,headResult->domain==8));
        Assert::IsFalse(wrongDomain.Admit(1,futureResult->domain==8));
        Assert::AreEqual(size_t(0),wrongDomain.Size());
        PresentationAnalysisBudget budget;
        const auto skipped=budget.Begin(2,1000000,1000000,true,false);
        Assert::AreEqual(int64_t(0),skipped.deadlineQpc);
        OptionalAnalysisPrefix expiredBudget;
        if(skipped.deadlineQpc>0) expiredBudget.Admit(0,headResult!=nullptr);
        Assert::AreEqual(size_t(0),expiredBudget.Size(),
            L"A skipped optional budget cannot publish a ready lookahead certificate");
        worker.Stop();
        Assert::IsTrue(lifetime.expired());
        Assert::AreEqual(73,headResult->pixel,
            L"Completed immutable measurement survives worker and source release");
        const auto metrics=worker.Snapshot();
        Assert::AreEqual(uint64_t(2),metrics.submitted);
        Assert::AreEqual(uint64_t(1),metrics.duplicate);
        Assert::AreEqual(uint64_t(1),metrics.full);
    }
    TEST_METHOD(ArWorkerReadyResultFromOldDomainCannotCertifyCurrentSource) {
        struct Measurement { uint64_t domain=0; int value=0; };
        using Worker=OptionalAnalysisWorker<Measurement>;
        Worker worker;
        auto slot=std::make_shared<Worker::Slot>();
        const auto awaitDomain=[&](uint64_t domain) {
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
            while(std::chrono::steady_clock::now()<deadline) {
                const auto ready=Worker::Ready(slot);
                if(ready && ready->domain==domain && !slot->pending.load()) return ready;
                std::this_thread::yield();
            }
            return std::shared_ptr<const Measurement>{};
        };
        Assert::IsTrue(worker.Submit(slot,2,40,40,[]{return Measurement{7,73};}));
        const auto old=awaitDomain(7);
        Assert::IsTrue(old!=nullptr);
        OptionalAnalysisPrefix wrongDomain;
        Assert::IsFalse(wrongDomain.Admit(0,old->domain==8));
        Assert::AreEqual(size_t(0),wrongDomain.Size());
        Assert::IsTrue(worker.Submit(slot,2,40,40,[]{return Measurement{8,74};}),
            L"The current interpretation must be measured despite an old ready result");
        const auto current=awaitDomain(8);
        worker.Stop();
        Assert::IsTrue(current!=nullptr);
        Assert::AreEqual(74,current->value);
        Assert::AreEqual(73,old->value,L"Replacing ready metadata must not mutate old source evidence");
        const auto metrics=worker.Snapshot();
        Assert::AreEqual(uint64_t(2),metrics.submitted);
        Assert::AreEqual(uint64_t(2),metrics.completed);
    }
    TEST_METHOD(OutputTelemetryKeepsSelectedPacketDistinctFromInputDebtKey) {
        AlphaPresentationTelemetry telemetry;
        AlphaPresentationRecord record;
        record.generation=1;record.sourceSequence=10;record.selectedSourceSequence=8;
        record.selectedSourcePts=.25;record.outputPts=.27;record.subtitleSourceSequence=8;
        record.presentId=42;record.temporalActive=true;
        telemetry.RecordSubmission(record);
        const auto& saved=telemetry.RecentRecords().back();
        Assert::AreEqual(uint64_t(10),saved.sourceSequence);
        Assert::AreEqual(uint64_t(8),saved.selectedSourceSequence);
        Assert::AreEqual(uint32_t(42),saved.presentId);
        Assert::AreEqual(.27,saved.outputPts,1e-9);
        Assert::AreEqual(uint64_t(8),saved.subtitleSourceSequence);
    }

    TEST_METHOD(MotionConfigLoadsAllSupportedOptionsAndRejectsUnknownMixer){
        char directory[MAX_PATH]{},path[MAX_PATH]{};GetTempPathA(MAX_PATH,directory);GetTempFileNameA(directory,"vpm",0,path);
        struct Cleanup{const char* path;~Cleanup(){DeleteFileA(path);}}cleanup{path};
        {std::ofstream file(path);file<<"[vprenderer]\n[vprenderer.motion]\nsmooth_motion: always\nframe_mixer: cubic\ndeinterlace: force\ndeinterlace_algorithm: yadif\nfield_order: bottom\ndeinterlace_cadence: frame\ndeinterlace_skip_spatial: true\n";}
        ConfigFile config;Assert::IsTrue(config.Load(path));RendererProfileConfig::Model model;std::string error;
        Assert::IsTrue(RendererProfileConfig::Read(config,model,error));
        MotionConfig::Settings settings;MotionConfig::Read(config,"vprenderer.motion",settings);
        Assert::IsTrue(settings.smoothMotion=="always"&&settings.mixer=="cubic"&&settings.deinterlace=="force"&&settings.algorithm=="yadif"&&settings.fieldOrder=="bottom"&&settings.cadence=="frame"&&settings.skipSpatial);
        std::string expected;Assert::IsFalse(RendererProfileConfig::ValidateProfileSetting("motion","frame_mixer","rife",expected));
    }

    TEST_METHOD(MatchedCadenceBypassesAndMismatchSchedulesEveryVsync){
        MotionConfig::Settings settings;settings.deinterlace="off";settings.smoothMotion="auto";
        TemporalRenderer r;r.Begin(settings,24,120,false,0,1,1,0,false);
        Assert::IsFalse(r.Active());Assert::AreEqual(size_t(1),r.outputs.size());
        size_t count=0;for(uint64_t i=0;i<24;++i){r.Begin(settings,24,60,false,0,2,i+1,double(i)/24,false);count+=r.outputs.size();}
        Assert::AreEqual(size_t(60),count);Assert::IsTrue(r.Mixing());
    }
    TEST_METHOD(FieldOrderChangeResetsHistoryAndLowerCadenceRetainsIt){
        GpuFixture g;MotionConfig::Settings settings;settings.cadence="frame";
        for(uint64_t i=0;i<3;++i){g.Upload(0,true);g.temporal.Begin(settings,30,60,true,1,1,i+1,double(i)/30,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i+1));}
        Assert::AreEqual(size_t(3),g.temporal.HistoryDepth());
        g.temporal.Begin(settings,30,60,true,2,1,4,3./30,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,4));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
    }
    TEST_METHOD(CompositionFixtureDirectHalfRenderBaseline){
        GpuFixture g;auto params=pl_render_default_params;
        params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
        g.UploadComposition(true,1);
        Assert::IsTrue(pl_render_image(g.renderer,&g.cleanInput,&g.output,&params));
        const auto first=g.Read(4,4);
        Assert::IsTrue(first[0]>230&&first[1]>230&&first[2]>230,
            (L"RGBA16F clean upload did not render white: "+GpuFixture::PixelText(first)).c_str());
        g.UploadComposition(false,2);
        Assert::IsTrue(pl_render_image(g.renderer,&g.cleanInput,&g.output,&params));
        const auto second=g.Read(4,4);
        Assert::IsTrue(second[0]<20&&second[1]<20&&second[2]<20,
            (L"RGBA16F clean upload did not render black: "+GpuFixture::PixelText(second)).c_str());
    }
    TEST_METHOD(SubtitleCompositionModeKeepsSmoothMotionCadenceAcrossCues){
        MotionConfig::Settings settings;settings.smoothMotion="always";
        TemporalRenderer r;
        size_t count=0;
        for(uint64_t i=1;i<=24;++i){
            const double pts=double(i)/24;
            r.Begin(settings,24,60,false,0,1,i,pts,false,true);
            Assert::IsTrue(r.Active());Assert::IsTrue(r.Mixing());
            count+=r.outputs.size();
        }
        Assert::AreEqual(size_t(60),count);
    }
    TEST_METHOD(InPlaceInputColorChangeRebuildsOnlyOnceBeforeTheNewDraws) {
        GpuFixture g;
        MotionConfig::Settings settings;
        settings.smoothMotion="auto"; settings.mixer="linear"; settings.deinterlace="off";
        uint64_t sequence=0;
        auto segment=[&](EOTF eotf,ColorSpace space,bool white,int count) {
            const auto first=sequence+1;
            for(int i=0;i<count;++i) {
                ++sequence;
                g.temporal.Begin(settings,24,60,false,0,1,sequence,(sequence-1)/24.,
                    false,true,false,eotf,space);
                Assert::IsTrue(g.temporal.ProgressiveMix() && !g.temporal.outputs.empty());
                if(!i) Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
                g.UploadComposition(white,0);
                Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,sequence,false));
                for(double pts:g.temporal.outputs) {
                    g.temporal.outputPts=pts;
                    if(i<2) {
                        Assert::IsFalse(g.temporal.CompositionOutputReady());
                        continue;
                    }
                    Assert::IsTrue(g.temporal.CompositionOutputReady());
                    Assert::AreEqual(first+uint64_t(i-2),g.temporal.SelectedPacketSequence());
                    const auto center=g.Draw();
                    for(int c:center) Assert::IsTrue(white?c>230:c<20);
                    g.temporal.MarkSubmitted();
                }
            }
        };
        segment(EOTF::PQ,ColorSpace::BT_2020,true,5);
        segment(EOTF::SDR,ColorSpace::REC_709,false,7);
        segment(EOTF::SDR,ColorSpace::BT_2020,true,4);
        segment(EOTF::HLG,ColorSpace::BT_2020,false,1);
        segment(EOTF::PQ,ColorSpace::BT_2020,true,5);
    }
    TEST_METHOD(ProgressiveMixClearsStaleBlackBarsAtOutputForEveryRefresh) {
        GpuFixture g;
        MotionConfig::Settings settings;
        settings.smoothMotion="auto"; settings.mixer="linear"; settings.deinterlace="off";
        const float poison[]={1.f,0.f,1.f};
        for(bool complete:{false,true}) {
            g.temporal.Clear();
            for(uint64_t i=1;i<=6;++i) {
                g.temporal.Begin(settings,24,60,false,0,1,i,(i-1)/24.,false,complete);
                Assert::IsTrue(g.temporal.ProgressiveMix());
                if(complete) {
                    g.UploadComposition(true,0);
                    Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,i,false));
                } else {
                    g.Upload(255);
                    Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i));
                }
                if(i<3)continue;
                for(double pts:g.temporal.outputs) {
                    g.temporal.outputPts=pts;
                    g.output.crop={0,0,64,64};
                    pl_frame_clear(g.device->gpu,&g.output,poison);
                    if(i==4)g.output.crop={0,12,64,52};
                    if(i==5)g.output.crop={8,0,56,64};
                    Assert::IsTrue(LibplaceboRenderParameters::OutputPassClearsMatte(g.output,pl_render_default_params));
                    for(int c:g.Draw())Assert::IsTrue(c>230);
                    for(int c:g.Read(1,1))Assert::IsTrue(i==4||i==5?c<3:c>230);
                    for(int c:g.Read(62,62))Assert::IsTrue(i==4||i==5?c<3:c>230);
                    g.temporal.MarkSubmitted();
                }
            }
        }
    }
    TEST_METHOD(CompositionModeTransitionResetsHistoryButKeepsMotionActive){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        g.Upload(50);g.temporal.Begin(settings,24,60,false,0,1,1,0,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,1));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.Begin(settings,24,60,false,0,1,2,1./24,false,true);
        Assert::IsTrue(g.temporal.Active());Assert::IsTrue(g.temporal.Mixing());
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        g.UploadComposition(false,0);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,2));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.Begin(settings,24,60,false,0,1,3,2./24,false,false);
        Assert::IsTrue(g.temporal.Mixing());Assert::IsTrue(g.temporal.outputs.size()>1);
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
    }
    TEST_METHOD(CompositionModeRetainsFieldCadenceAndParity){
        MotionConfig::Settings settings;TemporalRenderer r;
        r.Begin(settings,30,60,true,1,1,1,0,false,true);
        Assert::IsTrue(r.Active());Assert::AreEqual(size_t(2),r.outputs.size());
        r.Begin(settings,30,60,true,1,1,2,1./30,false,false);
        Assert::IsTrue(r.Active());Assert::AreEqual(size_t(2),r.outputs.size());
    }
    TEST_METHOD(CompositionBlendsTheCompleteProcessedSourceIncludingSubtitle){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.mixer="linear";settings.deinterlace="off";
        const pl_rect2d glyph{24,24,40,40};
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,glyph));
        g.temporal.outputPts=-1./24;
        Assert::IsFalse(g.temporal.CompositionOutputReady(),L"Future packet became presentable before its PTS");
        Assert::IsFalse(g.temporal.PreflightCompositionOutput(),L"Warmup output was not held");
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.UploadComposition(true,0);
        g.temporal.Begin(settings,24,60,false,0,1,2,1./24,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,2));
        g.temporal.outputPts=.5/24;
        const auto held=g.Draw();
        const auto mixedBackground=g.Read(4,4);
        Assert::AreEqual(uint64_t(1),g.temporal.LastSubtitleSequence());
        Assert::IsTrue(mixedBackground[0]>20&&mixedBackground[0]<240,(L"Clean background did not mix: "+GpuFixture::PixelText(mixedBackground)+L" glyph "+GpuFixture::PixelText(held)).c_str());
        Assert::IsTrue(held[0]>held[1]+20&&held[1]>20,L"Subtitle did not blend with the complete processed source");
        g.temporal.outputPts=1./24;
        const auto cleared=g.Draw();
        const auto clearBackground=g.Read(4,4);
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
        for(int c=0;c<3;++c)Assert::IsTrue(std::abs(cleared[c]-clearBackground[c])<=5,L"Empty cue retained an earlier glyph");
        g.UploadComposition(false,2);
        g.temporal.Begin(settings,24,60,false,0,1,3,2./24,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,3,glyph));
        g.temporal.outputPts=1.5/24;
        g.Draw();
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
        g.temporal.outputPts=2./24;
        const auto blue=g.Draw();
        Assert::AreEqual(uint64_t(3),g.temporal.LastSubtitleSequence());
        Assert::IsTrue(blue[2]>230&&blue[0]<20&&blue[1]<20,L"Opaque blue glyph did not replace the old cue");
    }
    // The reference path blends complete pictures, including their glyphs.
    // The trial may use the scheduled floor only at a proven/unknown cue edge;
    // equal current evidence must keep ordinary picture interpolation.
    TEST_METHOD(CueBoundaryTrialUsesScheduledPictureAndKeepsStableCueMix) {
        constexpr double sourceHz=24000.0/1001.0,displayHz=59.951;
        using Evidence=TemporalRenderer::CueMixEvidence;
        using Status=Evidence::Status;
        // disappearance, appearance, different cues, unchanged cue,
        // same association ID with different glyphs, UNKNOWN, absent/absent,
        // changed placement, changed context, incomplete glyph evidence.
        GpuFixture g;
        for(int scenario=0;scenario<10;++scenario)for(bool trial:{false,true}) {
            if(!trial&&scenario>3)continue; // representative old-path controls
            // Discard packet, temporal and peak history between cases while
            // retaining this device's compiled shader programs.
            g.temporal.ResetHistoryAfterSourceGap();
            g.temporal.SetCueBoundaryForTesting(trial);
            const auto before=g.temporal.ProcessingSnapshot();
            MotionConfig::Settings settings;
            settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
            TemporalRenderer::PresentationGeometry pose{};
            pose.valid=true;pose.cleaned=true;pose.visibleSafe=true;
            pose.familyBase=pose.sourceCrop=pose.verifiedVisible={0,0,64,64};
            pose.viewportEpoch=1;pose.owner=1;
            for(uint64_t sequence=1;sequence<=2;++sequence) {
                const bool first=sequence==1;
                const bool cue=scenario==0?first:scenario==1?!first:scenario==6?false:true;
                const bool blue=scenario==2&&!first || scenario==4&&!first;
                std::vector<float> picture(64*64*4);
                for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                    const size_t offset=(y*64+x)*4;
                    if(x<16)picture[offset+(first?0:2)]=1.0f; // source-owned motion sentinel
                    if(cue&&x>=24&&x<40&&y>=24&&y<40)picture[offset+(blue?2:0)]=1.0f;
                    picture[offset+3]=1.0f;
                }
                g.UploadFloatPixels(g.clean,picture);
                g.temporal.Begin(settings,sourceHz,displayHz,false,0,1,sequence,
                    double(sequence-1)/sourceHz,false,true);
                Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,sequence,cue));
                Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,pose));
                Evidence evidence{};evidence.contextFingerprint=(scenario==8&&!first)?43:42;
                evidence.status=cue?Status::Present:Status::ConfirmedAbsent;
                if(scenario==5 && !first)evidence.status=Status::Unknown;
                if(cue) {
                    evidence.cue=(scenario==2&&!first)?2:1;
                    evidence.glyphFingerprint=(scenario==9&&!first)?0:(blue?200:100);
                    evidence.placementFingerprint=(scenario==7&&!first)?301:300;
                }
                if(trial)Assert::IsTrue(g.temporal.AnnotateCueMixEvidence(sequence,evidence));
            }
            g.temporal.outputPts=.5/sourceHz;
            Assert::AreEqual(uint64_t(1),g.temporal.FloorPacketSequence());
            const auto glyph=g.Draw(),background=g.Read(4,4);
            const bool boundary=scenario!=3&&scenario!=6;
            if(trial && boundary) {
                Assert::IsTrue(background[0]>230&&background[2]<20,
                    L"Boundary output must use the scheduled floor picture, not a mixed or older picture");
                if(scenario==1)Assert::IsTrue(glyph[0]<20&&glyph[2]<20,L"Cue appeared before the scheduled floor");
                else Assert::IsTrue(glyph[0]>230&&glyph[2]<20,L"Selected cue must not blend with a different or missing cue");
            } else {
                Assert::IsTrue(background[0]>20&&background[0]<240&&background[2]>20&&background[2]<240,
                    L"Reference or same-cue outputs must retain source-picture mixing");
                if(scenario==3)Assert::IsTrue(glyph[0]>230&&glyph[2]<20,L"Unchanged cue lost opacity");
                if(!trial && (scenario==0||scenario==1))Assert::IsTrue(glyph[0]>20&&glyph[0]<240,
                    L"Reference cue edge did not preserve its characterized fade");
                if(!trial && (scenario==2||scenario==4))Assert::IsTrue(glyph[0]>20&&glyph[0]<240&&glyph[2]>20&&glyph[2]<240,
                    L"Reference different glyphs did not preserve the expected blend");
            }
            if(trial) {
                const auto stats=g.temporal.ProcessingSnapshot();
                if(boundary)Assert::IsTrue(stats.cueTrialFloorOnlyChanged+stats.cueTrialFloorOnlyUnknown+
                    stats.cueTrialFloorOnlyContext>before.cueTrialFloorOnlyChanged+
                    before.cueTrialFloorOnlyUnknown+before.cueTrialFloorOnlyContext,L"No cue-edge decision recorded");
                else Assert::IsTrue(stats.cueTrialMixedOutputs>before.cueTrialMixedOutputs,
                    L"Same-cue/empty picture mix was suppressed");
            }
        }
    }
    TEST_METHOD(CueTrialRetainsScheduledFloorWhenRadiusAndGeometryExcludeAllCandidates) {
        constexpr double sourceHz=24000.0/1001.0, displayHz=59.951;
        for(bool trial:{false,true}) {
            GpuFixture g;g.temporal.SetCueBoundaryForTesting(trial);
            MotionConfig::Settings settings;
            settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
            for(uint64_t sequence=1;sequence<=2;++sequence) {
                std::vector<float> pixels(64*64*4);
                for(size_t i=0;i<pixels.size();i+=4) {
                    pixels[i+(sequence==1?0:2)]=1.0f;pixels[i+3]=1.0f;
                }
                g.UploadFloatPixels(g.clean,pixels);
                // 2.4 source intervals is below the 2.5-interval history
                // reset threshold, but large enough to put the floor outside
                // linear's temporal radius at the chosen output PTS.
                const double pts=(sequence==1?0.0:2.4/sourceHz);
                g.temporal.Begin(settings,sourceHz,displayHz,false,0,1,sequence,pts,false,true);
                Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,sequence,false));
                TemporalRenderer::PresentationGeometry pose{};
                pose.valid=true;pose.cleaned=true;pose.visibleSafe=true;pose.viewportEpoch=1;pose.owner=1;
                pose.familyBase=sequence==1?pl_rect2d{0,0,64,64}:pl_rect2d{0,2,64,62};
                pose.sourceCrop=pose.verifiedVisible={0,0,64,64};
                Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,pose));
            }
            g.temporal.outputPts=1.4/sourceHz;
            Assert::AreEqual(uint64_t(1),g.temporal.FloorPacketSequence());
            Assert::AreEqual(uint64_t(1),g.temporal.SelectedPacketSequence());
            auto params=pl_render_default_params;params.dither_params=nullptr;
            params.deband_params=nullptr;params.peak_detect_params=nullptr;
            const bool rendered=g.temporal.Render(g.renderer,g.input,g.output,params);
            if(!trial) {
                Assert::IsFalse(rendered,L"Reference behavior changed for the empty admitted set");
            } else {
                Assert::IsTrue(rendered,L"Trial failed to draw the scheduled floor after geometry rejection");
                const auto pixel=g.Read(32,32);
                Assert::IsTrue(pixel[0]>230&&pixel[2]<20,L"Trial drew a future picture instead of the floor");
                Assert::IsTrue(g.temporal.ProcessingSnapshot().cueTrialFloorOnlyNoAdmissible>0);
            }
        }
    }
    TEST_METHOD(CueBoundaryEvidenceRejectsLateContradictoryAndDuplicateAnnotations) {
        using Evidence=TemporalRenderer::CueMixEvidence;
        using Status=Evidence::Status;
        GpuFixture g;
        MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        Evidence present{};present.status=Status::Present;present.cue=1;
        present.glyphFingerprint=2;present.placementFingerprint=3;present.contextFingerprint=4;
        Evidence absent{};absent.status=Status::ConfirmedAbsent;absent.contextFingerprint=4;
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24000.0/1001.0,59.951,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,1,true));
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(2,present),L"Future evidence attached to an old packet");
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,absent),L"Present cue was annotated absent");
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,{Status::MixClear,0,0,0,4}));
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,{Status::NativeText,0,1,0,4}));
        Assert::IsTrue(g.temporal.AnnotateCueMixEvidence(1,present));
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,present),L"Immutable evidence was overwritten");
        g.temporal.SetCueBoundaryForTesting(true);
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,present),L"Idempotent setter reset evidence");
        g.temporal.Begin(settings,24000.0/1001.0,59.951,false,0,1,2,1001.0/24000.0,false,true);
        Assert::IsTrue(g.temporal.CaptureCompleteComposition(g.device->gpu,g.cleanInput,2,false));
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(1,present),L"Late worker evidence changed old history");
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(2,present),L"Absent cue was annotated present");
        Assert::IsTrue(g.temporal.AnnotateCueMixEvidence(2,absent));
        g.temporal.SetCueBoundaryForTesting(false);g.temporal.SetCueBoundaryForTesting(true);
        Assert::IsFalse(g.temporal.AnnotateCueMixEvidence(2,absent),L"Mode toggle resurrected stale proof");
    }
    TEST_METHOD(CueBoundaryTrialDoesNotReplayOldMovieWhileSubtitleIsAbsentOrUnknown) {
        for(bool confirmedNoCue:{false,true}) {
            SubtitlePacketHoldFixture f;
            const auto capture=[&](uint64_t source,bool cue,bool oldScene) {
                std::vector<float> picture(64*64*4),layer(64*64*4);
                for(int y=0;y<64;++y)for(int x=0;x<64;++x) {
                    const size_t o=(y*64+x)*4;
                    picture[o]=picture[o+1]=picture[o+2]=oldScene?1.0f:0.0f;
                    picture[o+3]=1.0f;
                    if(x>=8&&x<16&&y>=40&&y<48) {
                        picture[o]=picture[o+2]=0;picture[o+1]=oldScene?0.0f:1.0f;
                    }
                    if(cue&&x>=24&&x<40&&y>=24&&y<40) {
                        layer[o]=1.0f;layer[o+3]=1.0f;
                    }
                    // Three binary channels encode this source's identity in
                    // movie pixels, independently of packet metadata.
                    if(x>=48&&x<56&&y>=8&&y<16)for(int c=0;c<3;++c)
                        picture[o+c]=(source&(1u<<c))?1.0f:0.0f;
                }
                f.g.Upload(0);f.g.UploadFloatPixels(f.g.clean,picture);f.g.UploadFloatPixels(f.g.layer,layer);
                f.g.temporal.Begin(f.settings,24000.0/1001.0,59.951,false,0,1,source,
                    double(source-1)/(24000.0/1001.0),false,true);
                Assert::IsTrue(f.g.temporal.CaptureComposition(f.g.device->gpu,f.g.cleanInput,
                    cue?f.g.layer:nullptr,source,{24,24,40,40}));
                auto pose=f.geometry;pose.cleaned=cue||confirmedNoCue;
                Assert::IsTrue(f.g.temporal.AnnotatePresentation(source,pose));
                f.g.temporal.outputPts=double(source-1)/(24000.0/1001.0);
            };
            capture(1,true,true);
            Assert::IsFalse(f.Select(11,7));f.Render(11);f.AssertOldPixels();
            uint64_t lastSubmitted=1;
            for(uint64_t source=2;source<=6;++source) {
                capture(source,false,false);
                for(int repeat=0;repeat<2;++repeat) {
                    f.g.temporal.outputPts=double(source-1)/(24000.0/1001.0)+repeat*.005;
                    Assert::IsFalse(f.Select(),L"Optional subtitle evidence selected an old complete movie picture");
                    Assert::AreEqual(source,f.g.temporal.FloorPacketSequence());
                    const auto selected=f.g.temporal.SelectedPacketSequence();
                    Assert::AreEqual(source,selected,L"Output did not select its scheduled temporal floor");
                    Assert::IsTrue(selected>=lastSubmitted,L"Selected source moved backward");
                    f.Render(11);f.AssertNewPixels();
                    const auto marker=f.g.Read(52,12);
                    for(int c=0;c<3;++c)Assert::IsTrue((source&(1u<<c))?marker[c]>230:marker[c]<20,
                        L"Rendered movie pixel marker came from a different source");
                    lastSubmitted=selected;
                }
            }
            Assert::AreEqual(uint64_t(0),f.g.temporal.ProcessingSnapshot().subtitleFallbackOutputs);
        }
    }
    TEST_METHOD(CompositionSnapshotsSurviveTextureReuseAndDuplicateCapture){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.mixer="linear";settings.deinterlace="off";
        const pl_rect2d glyph{24,24,40,40};
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,glyph));
        g.UploadComposition(true,2);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,glyph));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.outputPts=0;
        const auto pixel=g.Draw();
        Assert::AreEqual(uint64_t(1),g.temporal.LastSubtitleSequence());
        Assert::IsTrue(pixel[0]>pixel[2]+30,(L"Duplicate capture replaced the immutable first packet: "+GpuFixture::PixelText(pixel)).c_str());
        for(uint64_t i=2;i<=20;++i){
            g.temporal.Begin(settings,24,60,false,0,1,i,double(i-1)/24,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,i));
            Assert::IsTrue(g.temporal.HistoryDepth()<=8,L"Composition history exceeded its memory bound");
        }
        g.temporal.Clear();
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
    }
    TEST_METHOD(CompositionCaptureFailureDoesNotRetainBorrowedPixels){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        pl_frame invalid=g.cleanInput;invalid.planes[0].texture=nullptr;
        Assert::IsFalse(g.temporal.CaptureComposition(g.device->gpu,invalid,g.layer,1));
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.Begin(settings,24,60,false,0,2,2,1./24,true,true);
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,2));
        g.temporal.outputPts=1./24;g.Draw();
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
    }
    TEST_METHOD(CompositionRejectsNonNormalizedCleanFrameAndClearsHistory){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,{24,24,40,40}));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.Begin(settings,24,60,false,0,1,2,1./24,false,true);
        pl_frame invalid=g.cleanInput;invalid.crop={1,0,64,64};
        Assert::IsFalse(g.temporal.CaptureComposition(g.device->gpu,invalid,nullptr,2));
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
    }
    TEST_METHOD(CompositionModeRendersEveryMixerWithOpaqueGlyphs){
        for(const char* filter:{"oversample","hermite","linear","mitchell_clamp","cubic"}){
            GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
            settings.mixer=filter;settings.deinterlace="off";
            for(uint64_t i=0;i<7;++i){
                g.UploadComposition(i%2!=0,i==3?1:0);
                g.temporal.Begin(settings,24,60,false,0,1,i+1,double(i)/24,false,true);
                Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,
                    i==3?g.layer:nullptr,i+1,{24,24,40,40}));
            }
            g.temporal.outputPts=3./24;
            const auto glyph=g.Draw();
            Assert::AreEqual(uint64_t(4),g.temporal.LastSubtitleSequence());
            Assert::IsTrue(glyph[0]>230&&glyph[1]<20&&glyph[2]<20,(std::wstring(L"Mixer altered the opaque glyph: ")+GpuFixture::PixelText(glyph)).c_str());
        }
    }
    TEST_METHOD(CompositionCapturesSourceFramesWithNoScheduledOutput){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.mixer="linear";settings.deinterlace="off";
        bool sawEmpty=false;
        for(uint64_t i=1;i<=20;++i){
            g.UploadComposition(i%2!=0,0);
            g.temporal.Begin(settings,60,24,false,0,1,i,double(i-1)/60,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,i));
            if(g.temporal.outputs.empty()){
                sawEmpty=true;
                Assert::IsTrue(g.temporal.HasCurrentFrame(i),L"Zero-output source was not retained");
                Assert::IsTrue(g.temporal.skipOutput);
            }
        }
        Assert::IsTrue(sawEmpty,L"Fixture did not exercise a zero-output source frame");
    }
    TEST_METHOD(CompositionSnapshotDoesNotBorrowUploadTextures){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.mixer="linear";settings.deinterlace="off";
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,g.layer,1,{24,24,40,40}));
        pl_tex_destroy(g.device->gpu,&g.clean);pl_tex_destroy(g.device->gpu,&g.layer);
        g.cleanInput.planes[0].texture=nullptr;
        g.temporal.outputPts=0;
        const auto glyph=g.Draw();
        Assert::IsTrue(glyph[0]>230&&glyph[1]<20&&glyph[2]<20,(L"History borrowed an upload texture: "+GpuFixture::PixelText(glyph)).c_str());
    }
    TEST_METHOD(CompositionAppliesCropAndRotationOnce){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.mixer="linear";settings.deinterlace="off";
        std::vector<float> picture(64*64*4);
        for(int y=0;y<64;++y)for(int x=0;x<64;++x){
            const size_t o=(y*64+x)*4;
            picture[o]=x<32?1.0f:0.0f;
            picture[o+1]=y<32?1.0f:0.0f;
            picture[o+2]=x+y<64?1.0f:0.0f;picture[o+3]=1.0f;
        }
        g.UploadFloatPixels(g.clean,picture);
        g.input.crop={8,4,56,60};g.input.rotation=PL_ROTATION_90;
        pl_frame direct=g.cleanInput;direct.crop=g.input.crop;direct.rotation=g.input.rotation;
        auto params=pl_render_default_params;
        params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
        Assert::IsTrue(pl_render_image(g.renderer,&direct,&g.output,&params));
        const std::array<std::array<int,2>,5> points{{{8,8},{55,8},{32,32},{8,55},{55,55}}};
        std::array<std::array<int,3>,5> expected{};
        for(size_t i=0;i<points.size();++i)expected[i]=g.Read(points[i][0],points[i][1]);
        g.temporal.Begin(settings,24,60,false,0,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,1));
        g.temporal.outputPts=0;g.Draw();
        for(size_t i=0;i<points.size();++i){
            const auto pixel=g.Read(points[i][0],points[i][1]);
            for(int c=0;c<3;++c)Assert::IsTrue(std::abs(pixel[c]-expected[i][c])<=12,
                (L"Composition crop/rotation differs from direct render at "+
                    std::to_wstring(points[i][0])+L","+std::to_wstring(points[i][1])+L": "+
                    GpuFixture::PixelText(pixel)+L" expected "+GpuFixture::PixelText(expected[i])).c_str());
        }
    }
    TEST_METHOD(NativeCompositionKeepsFirstDuplicateCallbackAndDiscreteLayer){
        GpuFixture g;MotionConfig::Settings settings;settings.cadence="field";
        settings.deinterlace="force";g.Upload(0,true);g.UploadComposition(false,1);
        g.temporal.Begin(settings,30,60,true,1,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,1,
            [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                bounds={24,24,40,40};layer=g.layer;
                return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                    &g.clean,clean,true,false,false,&algorithm);
            },true));
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,1,
            [](const pl_frame&,const pl_deinterlace_params&,pl_frame&,pl_tex&,pl_rect2d&){return false;},false));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.temporal.outputPts=0;
        const auto red=g.Draw();
        Assert::AreEqual(uint64_t(1),g.temporal.LastSubtitleSequence());
        Assert::IsTrue(red[0]>230&&red[1]<20&&red[2]<20,
            (L"Native duplicate replaced first cue: "+GpuFixture::PixelText(red)).c_str());
        std::vector<float> blue(64*64*4,0.0f);
        for(int y=24;y<40;++y)for(int x=24;x<40;++x){
            const size_t o=(y*64+x)*4;blue[o+2]=1.0f;blue[o+3]=1.0f;
        }
        g.UploadFloatPixels(g.layer,blue);
        const auto repeated=g.Draw();
        Assert::IsTrue(repeated[0]>230&&repeated[1]<20&&repeated[2]<20,
            L"Prepared native layer borrowed reusable callback texture");
        g.temporal.Begin(settings,30,60,true,1,1,2,1./30,false,true);
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,2,
            [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                layer=nullptr;bounds={};
                return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                    &g.clean,clean,true,false,false,&algorithm);
            }));
        g.temporal.outputPts=1./30;g.Draw();
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
    }
    TEST_METHOD(NativeCompositionRetainsRawTextureAfterUploadRelease){
        GpuFixture g;MotionConfig::Settings settings;settings.cadence="field";
        settings.deinterlace="force";g.Upload(160);
        g.temporal.Begin(settings,30,60,true,1,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,1,
            [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                layer=nullptr;bounds={};
                return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                    &g.clean,clean,true,false,false,&algorithm);
            }));
        pl_tex_destroy(g.device->gpu,&g.source);
        g.input.planes[0].texture=g.clean;
        g.temporal.outputPts=0;
        const auto pixel=g.Draw();
        for(int c=0;c<3;++c)Assert::IsTrue(std::abs(pixel[c]-160)<=18,
            (L"Native history borrowed released raw texture: "+GpuFixture::PixelText(pixel)).c_str());
    }
    TEST_METHOD(NativeCompositionOversampleMixesAdjacentCleanFields){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";
        settings.cadence="frame";settings.mixer="oversample";settings.deinterlace="force";
        for(uint64_t i=0;i<5;++i){
            g.Upload(i%2?255:0);
            g.temporal.Begin(settings,30,60,true,1,1,i+1,double(i)/30,false,true);
            Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,i+1,
                [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                    pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                    layer=nullptr;bounds={};
                    return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                        &g.clean,clean,true,false,false,&algorithm);
                }));
        }
        g.temporal.outputPts=.75/30;
        const auto mixed=g.Draw();
        std::vector<float> white(64*64*4,1.0f);
        g.UploadFloatPixels(g.layer,white);
        pl_frame blackFrame=g.input,whiteFrame=g.cleanInput;
        blackFrame.repr.sys=PL_COLOR_SYSTEM_RGB;
        blackFrame.repr.levels=PL_COLOR_LEVELS_FULL;blackFrame.repr.alpha=PL_ALPHA_NONE;
        whiteFrame.planes[0].texture=g.layer;
        const pl_frame* pointers[]={&blackFrame,&whiteFrame,&blackFrame};
        const uint64_t signatures[]={1,2,3};
        using Timestamp=std::remove_const_t<std::remove_pointer_t<decltype(pl_frame_mix{}.timestamps)>>;
        const Timestamp timestamps[]={-.75,.25,1.25};
        pl_frame_mix direct{};direct.num_frames=3;direct.frames=pointers;
        direct.signatures=signatures;direct.timestamps=timestamps;direct.vsync_duration=.5f;
        auto params=pl_render_fast_params;params.frame_mixer=g.temporal.MixerParameters();
        pl_frame linearTarget=g.output;linearTarget.color.transfer=PL_COLOR_TRC_LINEAR;
        Assert::IsTrue(pl_render_image_mix(g.renderer,&direct,&linearTarget,&params));
        const auto expected=g.Read(32,32);
        Assert::IsTrue(expected[0]>40&&expected[0]<215,
            (L"Direct linear oversample reference did not blend: "+GpuFixture::PixelText(expected)).c_str());
        auto decodeSrgb=[](int code){
            const double value=double(code)/255.0;
            return value<=.04045?value/12.92:std::pow((value+.055)/1.055,2.4);
        };
        for(int c=0;c<3;++c)Assert::IsTrue(
            std::abs(decodeSrgb(mixed[c])-double(expected[c])/255.0)<=.03,
            (L"Native oversample differs from direct linear reference: "+GpuFixture::PixelText(mixed)+
                L" expected linear "+GpuFixture::PixelText(expected)).c_str());
        Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
    }
    TEST_METHOD(NativeCompositionPreparationFailureClearsHistory){
        GpuFixture g;MotionConfig::Settings settings;settings.cadence="field";
        settings.deinterlace="force";
        g.Upload(100);
        g.temporal.Begin(settings,30,60,true,1,1,1,0,false,true);
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,1,
            [](const pl_frame&,const pl_deinterlace_params&,pl_frame&,pl_tex&,pl_rect2d&){return false;}));
        g.temporal.outputPts=0;
        auto params=pl_render_default_params;
        params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
        Assert::IsFalse(g.temporal.PreflightCompositionOutput());
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::IsFalse(g.temporal.Render(g.renderer,g.input,g.output,params),
            L"Failed native preparation silently fell back to raw input");
        g.temporal.Begin(settings,30,60,true,1,1,2,1./30,false,true);
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,2,
            [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                layer=nullptr;bounds={};
                return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                    &g.clean,clean,true,false,false,&algorithm);
            }));
        g.temporal.outputPts=1./30;
        Assert::IsTrue(g.temporal.PreflightCompositionOutput());
        g.Draw();
    }
    TEST_METHOD(CompositionDeinterlaceProducesCorrectTopAndBottomFields){
        for(const char* algorithm:{"bob","yadif","bwdif"})for(int order:{1,2}){
            GpuFixture g;MotionConfig::Settings settings;settings.cadence="field";
            settings.algorithm=algorithm;settings.deinterlace="force";
            for(uint64_t i=0;i<5;++i){
                g.Upload(0,true);
                g.temporal.Begin(settings,30,60,true,order,1,i+1,double(i)/30,false,true);
                Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,i+1,
                    [&g](const pl_frame& field,const pl_deinterlace_params& algorithm,
                        pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                        layer=nullptr;bounds={};
                        return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                            &g.clean,clean,true,false,false,&algorithm);
                    }));
            }
            pl_frame direct=g.input;
            direct.first_field=order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM;
            direct.prev=&g.input;direct.next=&g.input;
            auto params=pl_render_default_params;
            params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
            auto directDeinterlace=g.temporal.DeinterlaceParameters();
            params.deinterlace_params=&directDeinterlace;
            direct.field=direct.first_field;
            Assert::IsTrue(pl_render_image(g.renderer,&direct,&g.output,&params));
            const auto directFirst=g.Read(32,32);const auto directFirstOdd=g.Read(32,33);
            direct.field=pl_field_other(direct.first_field);
            Assert::IsTrue(pl_render_image(g.renderer,&direct,&g.output,&params));
            const auto directSecond=g.Read(32,32);const auto directSecondOdd=g.Read(32,33);
            g.temporal.outputPts=3./30;
            const auto first=g.Draw();const auto firstOdd=g.Read(32,33);const auto firstErrors=pl_renderer_get_errors(g.renderer).errors;
            Assert::IsTrue(g.temporal.lastSubmittedField==(order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM));
            g.temporal.outputPts=3.5/30;
            const auto second=g.Draw();const auto secondOdd=g.Read(32,33);const auto secondErrors=pl_renderer_get_errors(g.renderer).errors;
            Assert::IsTrue(g.temporal.lastSubmittedField==(order==1?PL_FIELD_BOTTOM:PL_FIELD_TOP));
            const bool firstRed=first[0]>first[2]+30;
            const bool secondRed=second[0]>second[2]+30;
            const std::wstring context=std::wstring(algorithm,algorithm+strlen(algorithm))+L" order "+std::to_wstring(order)+L" first "+GpuFixture::PixelText(first)+L" second "+GpuFixture::PixelText(second)+L" firstOdd "+GpuFixture::PixelText(firstOdd)+L" secondOdd "+GpuFixture::PixelText(secondOdd)+L" direct "+GpuFixture::PixelText(directFirst)+L"/"+GpuFixture::PixelText(directSecond)+L" directOdd "+GpuFixture::PixelText(directFirstOdd)+L"/"+GpuFixture::PixelText(directSecondOdd)+L" errors "+std::to_wstring(static_cast<int>(firstErrors))+L"/"+std::to_wstring(static_cast<int>(secondErrors));
            for(int c=0;c<3;++c){
                Assert::IsTrue(std::abs(first[c]-directFirst[c])<=8&&
                    std::abs(second[c]-directSecond[c])<=8&&
                    std::abs(firstOdd[c]-directFirstOdd[c])<=8&&
                    std::abs(secondOdd[c]-directSecondOdd[c])<=8,
                    (L"Native field differs from direct deinterlace: "+context).c_str());
            }
            if(std::string(algorithm)!="bwdif"){
                Assert::IsTrue(firstRed != secondRed,(L"Alternating fields did not deinterlace: "+context).c_str());
                Assert::IsTrue(firstRed==(order==1),(L"First deinterlaced field has the wrong color: "+context).c_str());
            }
        }
    }
    TEST_METHOD(NativeCompositionSnapshotsDolbyMetadataBeforeCallback){
        GpuFixture g;MotionConfig::Settings settings;settings.cadence="field";
        settings.deinterlace="force";g.Upload(80);
        pl_dovi_metadata metadata{};metadata.nonlinear_offset[0]=.125f;
        g.input.repr.dovi=&metadata;
        g.temporal.Begin(settings,30,60,true,1,1,1,0,false,true);
        bool checked=false;
        Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.input,1,
            [&g,&metadata,&checked](const pl_frame& field,const pl_deinterlace_params& algorithm,
                pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                Assert::IsTrue(field.repr.dovi!=nullptr&&field.repr.dovi!=&metadata,
                    L"Native callback retained caller Dolby metadata pointer");
                Assert::IsTrue(std::abs(field.repr.dovi->nonlinear_offset[0]-.125f)<1e-6f,
                    L"Native callback saw mutated Dolby metadata");
                checked=true;layer=nullptr;bounds={};
                return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                    &g.clean,clean,true,false,false,&algorithm);
            }));
        metadata.nonlinear_offset[0]=.75f;
        g.temporal.outputPts=0;g.Draw();
        Assert::IsTrue(checked,L"Native callback was never invoked");
    }
    TEST_METHOD(NativeP010ChromaUpscalerChangesNoCuePixelsLikeDirectRender){
        std::array<std::vector<unsigned char>,2> native{},direct{};
        const pl_filter_config* filters[]={&pl_filter_bilinear,&pl_filter_bicubic};
        for(int mode=0;mode<2;++mode){
            GpuFixture g;g.CreateP010AlternatingChroma(true);
            MotionConfig::Settings settings;settings.cadence="field";
            settings.algorithm="bob";settings.deinterlace="force";
            auto sourceParams=pl_render_default_params;
            sourceParams.plane_upscaler=filters[mode];
            sourceParams.dither_params=nullptr;sourceParams.deband_params=nullptr;
            sourceParams.peak_detect_params=nullptr;
            const auto sourceOptions=CaptureSubtitleSourceProcessingOptions(sourceParams);
            for(uint64_t i=0;i<3;++i){
                g.temporal.Begin(settings,30,60,true,1,1,i+1,double(i)/30,false,true);
                Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.p010Input,i+1,
                    [&g,sourceOptions](const pl_frame& field,const pl_deinterlace_params& deinterlace,
                        pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                        layer=nullptr;bounds={};
                        return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                            &g.clean,clean,true,false,false,&deinterlace,&sourceOptions);
                    }));
            }
            g.temporal.outputPts=1./30;g.Draw();native[mode]=g.ReadPixels();
            pl_frame raw=g.p010Input;raw.field=PL_FIELD_TOP;raw.first_field=PL_FIELD_TOP;
            raw.prev=&g.p010Input;raw.next=&g.p010Input;
            auto deinterlace=g.temporal.DeinterlaceParameters();
            sourceParams.deinterlace_params=&deinterlace;
            Assert::IsTrue(pl_render_image(g.renderer,&raw,&g.output,&sourceParams),
                L"Direct P010 chroma-filter render failed");
            direct[mode]=g.ReadPixels();
        }
        int directDelta=0,nativeDelta=0,deltaError=0;
        for(int y=8;y<56;++y)for(int x=8;x<56;++x)for(int c=0;c<3;++c){
            const size_t o=(y*64+x)*4+c;
            const int reference=int(direct[0][o])-int(direct[1][o]);
            const int actual=int(native[0][o])-int(native[1][o]);
            directDelta=(std::max)(directDelta,std::abs(reference));
            nativeDelta=(std::max)(nativeDelta,std::abs(actual));
            if(std::abs(reference)>=4)
                deltaError=(std::max)(deltaError,std::abs(actual-reference));
        }
        Assert::IsTrue(directDelta>=4,
            (L"P010 impulse did not distinguish direct chroma filters: max="+
                std::to_wstring(directDelta)).c_str());
        Assert::IsTrue(nativeDelta>=4,
            (L"Native no-cue P010 lost configured chroma filter: max="+
                std::to_wstring(nativeDelta)).c_str());
        Assert::IsTrue(deltaError<=10,
            (L"Native chroma-filter pixel effect differs from direct render: max="+
                std::to_wstring(deltaError)+L" direct="+std::to_wstring(directDelta)+
                L" native="+std::to_wstring(nativeDelta)).c_str());
    }
    TEST_METHOD(NativeP010ChromaFieldsMatchDirectLibplacebo){
        // A null plane scaler inherits the main scaler. Normalization uses
        // fast defaults, whereas the independent raw render uses quality
        // defaults, so compare the same chroma policy on all routes. Keep the
        // default normalization branch as well as explicit configured scalers.
        for(const pl_filter_config* filter:{static_cast<const pl_filter_config*>(nullptr),
            &pl_filter_bilinear,&pl_filter_lanczos})
        for(const char* algorithm:{"bob","yadif","bwdif"})for(int order:{1,2}){
            GpuFixture g;g.CreateP010AlternatingChroma();
            auto sourceParams=pl_render_default_params;
            sourceParams.plane_upscaler=filter?filter:&pl_filter_bilinear;
            sourceParams.plane_downscaler=sourceParams.plane_upscaler;
            sourceParams.dither_params=nullptr;sourceParams.deband_params=nullptr;
            sourceParams.peak_detect_params=nullptr;
            const auto sourceOptions=CaptureSubtitleSourceProcessingOptions(sourceParams);
            Assert::IsTrue(sourceOptions.planeUpscaler==sourceParams.plane_upscaler,
                L"Configured chroma upscaler must reach source normalization");
            Assert::IsTrue(sourceOptions.planeDownscaler==sourceParams.plane_downscaler,
                L"Configured chroma downscaler must reach source normalization");
            MotionConfig::Settings settings;settings.cadence="field";
            settings.algorithm=algorithm;settings.deinterlace="force";
            for(uint64_t i=0;i<5;++i){
                g.temporal.Begin(settings,30,60,true,order,1,i+1,double(i)/30,false,true);
                Assert::IsTrue(g.temporal.CaptureNativeComposition(g.device->gpu,g.p010Input,i+1,
                    [&g,sourceOptions,filter](const pl_frame& field,const pl_deinterlace_params& deinterlace,
                        pl_frame& clean,pl_tex& layer,pl_rect2d& bounds){
                        layer=nullptr;bounds={};
                        return RenderSubtitleFullRaster(g.preparation,g.device->gpu,field,nullptr,
                            &g.clean,clean,true,false,false,&deinterlace,filter?&sourceOptions:nullptr);
                    }));
            }
            auto renderDirect=[&](pl_field parity){
                pl_frame raw=g.p010Input;raw.first_field=order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM;
                raw.field=parity;raw.prev=&g.p010Input;raw.next=&g.p010Input;
                const auto deinterlace=g.temporal.DeinterlaceParameters();
                pl_frame normalized{};
                Assert::IsTrue(RenderSubtitleFullRaster(g.preparation,g.device->gpu,raw,nullptr,
                    &g.clean,normalized,true,false,false,&deinterlace,filter?&sourceOptions:nullptr),L"Direct P010 normalization failed");
                auto params=pl_render_default_params;
                params.dither_params=nullptr;params.deband_params=nullptr;params.peak_detect_params=nullptr;
                Assert::IsTrue(pl_render_image(g.renderer,&normalized,&g.output,&params),L"Direct P010 output failed");
                return g.Read(32,32);
            };
            auto renderRaw=[&](pl_field parity){
                pl_frame raw=g.p010Input;raw.first_field=order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM;
                raw.field=parity;raw.prev=&g.p010Input;raw.next=&g.p010Input;
                auto deinterlace=g.temporal.DeinterlaceParameters();
                auto params=sourceParams;
                params.deinterlace_params=&deinterlace;
                Assert::IsTrue(pl_render_image(g.renderer,&raw,&g.output,&params),
                    L"Independent raw P010 deinterlace failed");
                return g.Read(32,32);
            };
            const auto firstField=order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM;
            const auto directFirst=renderDirect(firstField);
            const auto directSecond=renderDirect(pl_field_other(firstField));
            const auto rawFirst=renderRaw(firstField);
            const auto rawSecond=renderRaw(pl_field_other(firstField));
            g.temporal.outputPts=3./30;
            const auto nativeFirst=g.Draw();
            g.temporal.outputPts=3.5/30;
            const auto nativeSecond=g.Draw();
            const std::wstring label=std::wstring(!filter?L"fast defaults ":
                filter==&pl_filter_bilinear?L"bilinear ":L"Lanczos ")+
                std::wstring(algorithm,algorithm+strlen(algorithm))+
                L" order "+std::to_wstring(order)+L" direct "+GpuFixture::PixelText(directFirst)+
                L"/"+GpuFixture::PixelText(directSecond)+L" raw "+
                GpuFixture::PixelText(rawFirst)+L"/"+GpuFixture::PixelText(rawSecond)+
                L" native "+GpuFixture::PixelText(nativeFirst)+L"/"+GpuFixture::PixelText(nativeSecond);
            for(int c=0;c<3;++c){
                Assert::IsTrue(std::abs(nativeFirst[c]-directFirst[c])<=4&&
                    std::abs(nativeSecond[c]-directSecond[c])<=4,
                    (L"Native P010 chroma field differs from normalized reference: "+label).c_str());
                Assert::IsTrue(std::abs(nativeFirst[c]-rawFirst[c])<=12&&
                    std::abs(nativeSecond[c]-rawSecond[c])<=12,
                    (L"Native P010 chroma field differs from independent raw deinterlace: "+label).c_str());
            }
            Assert::AreEqual(uint64_t(0),g.temporal.LastSubtitleSequence());
        }
    }
    TEST_METHOD(DefaultOffDoesNotAllocateTemporalHistory){
        MotionConfig::Settings settings;TemporalRenderer r;r.Begin(settings,24,60,false,0,1,1,0,false);
        Assert::IsFalse(r.Active());Assert::AreEqual(0.0,r.DelayMs());
    }
    TEST_METHOD(UnknownFieldOrderDoesNotDeinterlaceProgressiveOrGuessInterlace){
        MotionConfig::Settings settings;TemporalRenderer r;r.Begin(settings,30,60,true,0,1,1,0,false);
        Assert::IsFalse(r.Active());Assert::IsTrue(r.status.find("field order unavailable")!=std::string::npos);
        r.Begin(settings,30,60,false,1,1,2,1./30,false);Assert::IsFalse(r.Active());
    }
    TEST_METHOD(LinearMixerRetainsSourceAfterUploadTextureIsReleased){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        for(uint64_t i=0;i<6;++i){g.Upload(static_cast<int>(i)*30);g.temporal.Begin(settings,24,60,false,0,1,i+1,double(i)/24,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i+1));}
        Assert::AreEqual(size_t(6),g.temporal.HistoryDepth());
        g.temporal.outputPts=3.5/24.;pl_tex_destroy(g.device->gpu,&g.source);g.input.planes[0].texture=nullptr;
        g.Draw();
    }
    TEST_METHOD(AllMixerFiltersRenderOnGpu){
        for(const char* filter:{"oversample","hermite","linear","mitchell_clamp","cubic"}){
            GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";settings.mixer=filter;settings.deinterlace="off";
            for(uint64_t i=0;i<7;++i){g.Upload(static_cast<int>(i)*25);g.temporal.Begin(settings,24,60,false,0,1,i+1,double(i)/24,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i+1));}
            const pl_filter_config* requested=nullptr;
            for(const pl_filter_preset* preset=pl_frame_mixers;preset->name;++preset)if(settings.mixer==preset->name)requested=preset->filter;
            Assert::IsTrue(g.temporal.MixerParameters()==requested);g.temporal.outputPts=3.5/24.;g.Draw();
        }
    }
    TEST_METHOD(AlgorithmsReceiveBothFieldsInTopAndBottomOrder){
        for(const char* algorithm:{"bob","yadif","bwdif"})for(int order:{1,2}){
            GpuFixture g;MotionConfig::Settings settings;settings.algorithm=algorithm;
            for(uint64_t i=0;i<5;++i){g.Upload(0,true);g.temporal.Begin(settings,30,60,true,order,1,i+1,double(i)/30,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,i+1));}
            Assert::IsTrue(g.temporal.DeinterlaceParameters().algo==(settings.algorithm=="bob"?PL_DEINTERLACE_BOB:settings.algorithm=="yadif"?PL_DEINTERLACE_YADIF:PL_DEINTERLACE_BWDIF));
            g.temporal.outputPts=3./30;g.Draw();
            Assert::IsTrue(g.temporal.lastSubmittedField==(order==1?PL_FIELD_TOP:PL_FIELD_BOTTOM),L"First submitted field parity incorrect");
            g.temporal.outputPts=3.5/30;g.Draw();
            Assert::IsTrue(g.temporal.lastSubmittedField==(order==1?PL_FIELD_BOTTOM:PL_FIELD_TOP),L"Second submitted field parity incorrect");
        }
    }
    TEST_METHOD(SubtitleStyleEpochChangeClearsSameSourceBeforeRecapture){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        g.UploadComposition(false,1);
        g.temporal.Begin(settings,24,60,false,0,101,7,0,false,true);
        Assert::IsTrue(g.temporal.CaptureComposition(
            g.device->gpu,g.cleanInput,g.layer,7,{24,24,40,40}));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        g.UploadComposition(false,2);
        // The host folds subtitle style into the capture epoch before Begin.
        // A paused packet can keep its source sequence while style changes.
        g.temporal.Begin(settings,24,60,false,0,102,7,0,false,true);
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::IsTrue(g.temporal.CaptureComposition(
            g.device->gpu,g.cleanInput,g.layer,7,{24,24,40,40}));
        g.temporal.outputPts=0;
        const auto glyph=g.Draw();
        Assert::IsTrue(glyph[2]>230&&glyph[0]<20&&glyph[1]<20,
            (std::wstring(L"Previous subtitle style survived capture epoch: ")+
                GpuFixture::PixelText(glyph)).c_str());
    }    TEST_METHOD(ClassicZeroOutputPacketReplaysItsOwnCropAtLaterGpuOutput){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        std::vector<unsigned char> picture(64*64*4,255);
        for(int y=0;y<64;++y)for(int x=0;x<32;++x){
            const size_t o=(y*64+x)*4;
            picture[o]=picture[o+1]=picture[o+2]=0;
        }
        pl_tex_transfer_params upload{};upload.tex=g.source;upload.ptr=picture.data();
        Assert::IsTrue(pl_tex_upload(g.device->gpu,&upload));
        TemporalPresentationLedger<int> crops;
        std::array<bool,40> skipped{};
        int evaluations=0;
        bool replayed=false;
        for(uint64_t sequence=1;sequence<=32&&!replayed;++sequence){
            g.temporal.Begin(settings,60,24,false,0,1,sequence,
                double(sequence-1)/60,false,false);
            Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,sequence));
            skipped[sequence]=g.temporal.skipOutput;
            Assert::IsTrue(crops.Ensure({1,sequence,1,1},[&](int& half){
                ++evaluations;half=skipped[sequence]?0:1;return true;
            }));
            Assert::AreEqual(int(sequence),evaluations);
            if(skipped[sequence]){
                Assert::IsTrue(g.temporal.HasCurrentFrame(sequence));
                continue;
            }
            const uint64_t selected=g.temporal.SelectedPacketSequence();
            if(!selected||selected==sequence||!skipped[selected])continue;
            const int* selectedHalf=crops.Find({1,selected,1,1});
            Assert::IsNotNull(selectedHalf);
            Assert::AreEqual(0,*selectedHalf);
            g.input.crop={0,0,32,64};
            const auto pixel=g.Draw();
            Assert::IsTrue(pixel[0]<20&&pixel[1]<20&&pixel[2]<20,
                (std::wstring(L"Classic skipped source lost its selected crop: ")+
                    GpuFixture::PixelText(pixel)).c_str());
            replayed=true;
        }
        Assert::IsTrue(replayed,
            L"Classic 60-to-24 scheduler did not replay a skipped source packet");
    }    TEST_METHOD(ZeroOutputPacketReplaysItsOwnCropAtLaterGpuOutput){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        std::vector<float> picture(64*64*4,1.0f);
        for(int y=0;y<64;++y)for(int x=0;x<32;++x){
            const size_t o=(y*64+x)*4;
            picture[o]=picture[o+1]=picture[o+2]=0.0f;
        }
        g.UploadFloatPixels(g.clean,picture);
        TemporalPresentationLedger<int> crops;
        std::array<bool,40> sourceHadNoOutput{};
        int sourceEvaluations=0;
        bool replayedSkippedSource=false;
        for(uint64_t sequence=1;sequence<=32&&!replayedSkippedSource;++sequence){
            const double pts=double(sequence-1)/60.0;
            g.temporal.Begin(settings,60,24,false,0,1,sequence,pts,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(
                g.device->gpu,g.cleanInput,nullptr,sequence));
            const bool noOutput=g.temporal.skipOutput;
            sourceHadNoOutput[sequence]=noOutput;
            const TemporalPresentationKey key{1,sequence,1,1};
            Assert::IsTrue(crops.Ensure(key,[&](int& cropHalf){
                ++sourceEvaluations;
                cropHalf=noOutput?0:1;
                return true;
            }));
            Assert::AreEqual(int(sequence),sourceEvaluations);
            if(noOutput){
                Assert::IsTrue(g.temporal.HasCurrentFrame(sequence));
                continue;
            }
            const uint64_t selected=g.temporal.SelectedPacketSequence();
            if(!selected||selected==sequence||!sourceHadNoOutput[selected])continue;
            const int* selectedHalf=crops.Find({1,selected,1,1});
            Assert::IsNotNull(selectedHalf);
            Assert::AreEqual(0,*selectedHalf);
            g.input.crop=*selectedHalf==0?pl_rect2df{0,0,32,64}:pl_rect2df{32,0,64,64};
            const auto selectedPixel=g.Draw();
            Assert::IsTrue(selectedPixel[0]<20&&selectedPixel[1]<20&&selectedPixel[2]<20,
                (std::wstring(L"Delayed zero-output source lost its crop: ")+
                    GpuFixture::PixelText(selectedPixel)).c_str());
            const int evaluationsBeforeRepeat=sourceEvaluations;
            Assert::IsTrue(crops.Ensure(key,[&](int&){++sourceEvaluations;return true;}));
            Assert::AreEqual(evaluationsBeforeRepeat,sourceEvaluations);
            const auto repeatedPixel=g.Draw();
            Assert::AreEqual(selectedPixel[0],repeatedPixel[0]);
            replayedSkippedSource=true;
        }
        Assert::IsTrue(replayedSkippedSource,
            L"60-to-24 scheduler never selected a previously captured zero-output packet");
    }    TEST_METHOD(IncompatibleInterlaceNeighborsFallBackToBob)
    {
        auto renderField=[](const char* algorithm,bool invalidateNeighbors){
            GpuFixture g;MotionConfig::Settings settings;
            settings.deinterlace="force";settings.algorithm=algorithm;
            settings.cadence="frame";settings.smoothMotion="off";
            TemporalRenderer::PresentationGeometry geometry{};
            geometry.familyBase={0,0,64,64};geometry.sourceCrop={0,0,64,64};
            geometry.viewportEpoch=4;geometry.owner=1;geometry.valid=true;
            for(uint64_t sequence=1;sequence<=3;++sequence){
                g.Upload(0,true);
                g.temporal.Begin(settings,30,30,true,1,1,sequence,
                    double(sequence-1)/30,false,false);
                Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,sequence));
                auto packet=geometry;
                if(invalidateNeighbors && sequence!=2)
                    packet.familyBase={0,4,64,60};
                Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,packet));
            }
            g.temporal.outputPts=1./30;
            Assert::AreEqual(uint64_t(2),g.temporal.SelectedPacketSequence());
            g.Draw();
            return g.ReadPixels();
        };
        const auto expectedBob=renderField("bob",false);
        const auto missingNeighbors=renderField("bwdif",true);
        Assert::AreEqual(expectedBob.size(),missingNeighbors.size());
        int maxError=0;
        for(size_t i=0;i<expectedBob.size();++i)
            maxError=(std::max)(maxError,
                std::abs(int(expectedBob[i])-int(missingNeighbors[i])));
        Assert::IsTrue(maxError<=2,
            (std::wstring(L"Incompatible BWDIF neighbors did not fall back to Bob; max error=")+
                std::to_wstring(maxError)).c_str());
    }    TEST_METHOD(EmptyPixelSafeBandsPermitMixAcrossDifferentSourceCrops){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        TemporalRenderer::PresentationGeometry geometry{};
        geometry.familyBase={0,0,64,64};geometry.sourceCrop={0,0,64,64};
        geometry.viewportEpoch=4;geometry.owner=1;
        geometry.valid=true;geometry.visibleSafe=true;
        for(uint64_t sequence=1;sequence<=3;++sequence){
            g.Upload(sequence==2?255:0);
            g.temporal.Begin(settings,24,60,false,0,1,sequence,
                double(sequence-1)/24,false,false);
            Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,sequence));
            auto candidate=geometry;
            if(sequence==3)candidate.sourceCrop={0,2,64,62};
            Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,candidate));
        }
        g.temporal.outputPts=1.5/24;
        Assert::AreEqual(uint64_t(2),g.temporal.SelectedPacketSequence());
        const auto unknownBands=g.Draw();
        Assert::IsTrue(unknownBands[0]>220,
            (std::wstring(L"Unknown empty bands incorrectly mixed: ")+
                GpuFixture::PixelText(unknownBands)).c_str());

        auto safe=geometry;safe.sourceCrop={0,2,64,62};safe.emptyBandsSafe=true;
        Assert::IsTrue(g.temporal.AnnotatePresentation(3,safe));
        const auto pixelSafe=g.Draw();
        Assert::IsTrue(pixelSafe[0]<unknownBands[0]-30,
            (std::wstring(L"Proved empty bands did not permit mixing: ")+
                GpuFixture::PixelText(pixelSafe)).c_str());

        safe.viewportEpoch=5;
        Assert::IsTrue(g.temporal.AnnotatePresentation(3,safe));
        const auto staleEpoch=g.Draw();
        Assert::IsTrue(staleEpoch[0]>220,
            (std::wstring(L"Stale viewport neighbor mixed: ")+
                GpuFixture::PixelText(staleEpoch)).c_str());
    }    TEST_METHOD(IncompatibleGeometryNeighborDoesNotBlendIntoSelectedPicture){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        TemporalRenderer::PresentationGeometry geometry{};
        geometry.familyBase={0,0,64,64};geometry.sourceCrop={0,0,64,64};
        geometry.verifiedVisible={0,0,64,64};geometry.viewportEpoch=4;
        geometry.owner=1;geometry.valid=true;geometry.visibleSafe=true;geometry.cleaned=true;
        for(uint64_t sequence=1;sequence<=3;++sequence){
            g.UploadComposition(sequence==2,0);
            g.temporal.Begin(settings,24,60,false,0,1,sequence,
                double(sequence-1)/24,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(
                g.device->gpu,g.cleanInput,nullptr,sequence));
            auto packetGeometry=geometry;
            if(sequence==3)packetGeometry.familyBase={0,4,64,60};
            Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,packetGeometry));
        }
        g.temporal.outputPts=1.5/24;
        Assert::AreEqual(uint64_t(2),g.temporal.SelectedPacketSequence());
        const auto isolated=g.Draw();
        Assert::IsTrue(isolated[0]>220,
            (std::wstring(L"Incompatible neighbor bled into selected picture: ")+
                GpuFixture::PixelText(isolated)).c_str());
        Assert::IsTrue(g.temporal.AnnotatePresentation(3,geometry));
        const auto compatible=g.Draw();
        Assert::IsTrue(compatible[0]<isolated[0]-30,
            (std::wstring(L"Compatible neighbor did not mix: ")+
                GpuFixture::PixelText(compatible)).c_str());
    }    TEST_METHOD(SourceSequenceGapClearsSelectedPacketBeforeNewCapture){
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        g.Upload(0);g.temporal.Begin(settings,24,60,false,0,1,100,0,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,100));
        g.Upload(128);g.temporal.Begin(settings,24,60,false,0,1,101,1./24,false);
        Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,101));
        Assert::AreEqual(size_t(2),g.temporal.HistoryDepth());
        g.temporal.outputPts=1./24;
        Assert::AreEqual(uint64_t(101),g.temporal.SelectedPacketSequence());

        // A dropped capture packet resets temporal history before the next
        // output can select any crop or cue from the prior source generation.
        g.temporal.Begin(settings,24,60,false,0,1,116,2./24,false);
        Assert::AreEqual(size_t(0),g.temporal.HistoryDepth());
        Assert::AreEqual(uint64_t(0),g.temporal.SelectedPacketSequence());
        g.Upload(255);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,116));
        g.temporal.outputPts=2./24;
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());
        Assert::AreEqual(uint64_t(116),g.temporal.SelectedPacketSequence());
    }    TEST_METHOD(DiscontinuityClearsHistoryInsteadOfMixingOldSource){
        GpuFixture g;MotionConfig::Settings settings;settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        g.Upload(0);g.temporal.Begin(settings,24,60,false,0,1,1,0,false);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,1));
        g.Upload(255);g.temporal.Begin(settings,24,60,false,0,2,2,1./24,true);Assert::IsTrue(g.temporal.Capture(g.device->gpu,g.input,2));
        Assert::AreEqual(size_t(1),g.temporal.HistoryDepth());g.temporal.outputPts=1./24;g.Draw();
    }
    TEST_METHOD(ChromaDefaultAndExplicitScalerReachRenderParameters){
        LibplaceboRenderParameters::Settings settings;LibplaceboRenderParameters::Projection projection;std::string error;
        Assert::IsTrue(LibplaceboRenderParameters::Build(settings,false,projection,error));
        Assert::IsTrue(projection.renderParams.plane_upscaler==&pl_filter_bicubic);
        settings.chromaUpscaler="bilinear";Assert::IsTrue(LibplaceboRenderParameters::Build(settings,false,projection,error));
        Assert::IsTrue(projection.renderParams.plane_upscaler==&pl_filter_bilinear);
    }
};

namespace VideoProcessorTest {
TEST_CLASS(SourceUploadBatchTests) {
public:
    TEST_METHOD(NativeHistoryRetainsBothPlanesWhenWorkerOutputIsOverwritten) {
        for(int chromaHeight:{32,64}) {
            D3D11PlanarStage stage;
            GpuFixture g;
            Assert::IsTrue(stage.Start(g.device->device,64,64,chromaHeight,false,true));
            if(!D3D11PlanarStage::SupportsHistoryViews(g.device->device)) {
                for(int p=0;p<2;++p) {
                    D3D11_TEXTURE2D_DESC desc{};
                    stage.Plane(p)->GetDesc(&desc);
                    Assert::IsTrue((desc.BindFlags&D3D11_BIND_UNORDERED_ACCESS)==0);
                }
                Logger::WriteMessage("Checked sampling-only fallback on this adapter");
                continue;
            }
            Logger::WriteMessage("Checking two-plane GPU history readback");
            const auto gpu=g.device->gpu;
            auto input=g.input;
            input.num_planes=2;
            input.repr=pl_color_repr_hdtv;
            for(int i=0;i<2;++i) {
                pl_d3d11_wrap_params wrap{};wrap.tex=stage.Plane(i);
                auto& tex=i?g.chroma:g.luma;
                tex=pl_d3d11_wrap(gpu,&wrap);
                Assert::IsTrue(TemporalRenderer::CanRetainStagedPlane(tex));
                input.planes[i]={};
                input.planes[i].texture=tex;
                input.planes[i].components=i+1;
                input.planes[i].component_mapping[0]=i;
                if(i)input.planes[i].component_mapping[1]=2;
            }
            auto initial=std::make_shared<std::vector<uint16_t>>(64*(64+chromaHeight),0);
            D3D11PlanarStage::Source head{1,1,initial,
                reinterpret_cast<const uint8_t*>(initial->data()),initial->size()*sizeof(uint16_t)};
            auto upload=[&](uint64_t seq) {
                auto data=std::make_shared<std::vector<uint16_t>>(64*(64+chromaHeight));
                for(size_t k=0;k<data->size();++k)(*data)[k]=uint16_t(((k*31+seq*113)%1024)<<6);
                D3D11PlanarStage::Source src{1,seq,data,
                    reinterpret_cast<const uint8_t*>(data->data()),data->size()*sizeof(uint16_t)};
                // Advance accepts only a real queue head with a successor.
                stage.Advance(head,src,false);
                Assert::IsTrue(stage.Describe(src).offer!=0,L"Successor was not offered");
                // Only the offscreen test waits for completion to force a hit.
                const auto deadline=GetTickCount64()+2000;
                while(!stage.Ready(src) && GetTickCount64()<deadline)Sleep(1);
                Assert::IsTrue(stage.Ready(src),L"Worker did not finish the offered source");
                stage.Advance(src,{},false);
                Assert::IsTrue(stage.Resident(src),L"Source was not issued");
                head=src;
                return data;
            };
            const auto first=upload(2);
            MotionConfig::Settings cfg{};
            cfg.filmFi=true;cfg.filmFiSports=true;cfg.filmFiSportsFps=60;
            g.temporal.Begin(cfg,60.,60.,false,0,1,2,2./60.,false,true,false,
                EOTF::SDR,ColorSpace::REC_709,true);
            Assert::IsTrue(g.temporal.FilmFiActive() && g.temporal.Capture(gpu,input,2));
            upload(3);
            auto params=pl_render_fast_params;
            const auto kept=g.temporal.NlsPreparationInput(input,params);
            Assert::AreEqual(2,kept.num_planes);
            for(int i=0;i<2;++i) {
                auto saved=kept.planes[i].texture;
                Assert::IsTrue(saved && saved!=input.planes[i].texture && !saved->params.host_writable);
                pl_tex_params out{};
                out.w=saved->params.w;out.h=saved->params.h;out.format=saved->params.format;
                out.host_readable=out.blit_dst=true;
                auto staging=pl_tex_create(gpu,&out);
                Assert::IsTrue(staging!=nullptr);
                pl_tex_blit_params copy{};copy.src=saved;copy.dst=staging;
                pl_tex_blit(gpu,&copy);
                std::vector<uint16_t> actual(64*(i?chromaHeight:64));
                pl_tex_transfer_params read{};read.tex=staging;read.ptr=actual.data();
                const bool ok=pl_tex_download(gpu,&read);
                pl_tex_destroy(gpu,&staging);
                Assert::IsTrue(ok && std::equal(actual.begin(),actual.end(),first->begin()+i*64*64));
            }
        }
    }
    TEST_METHOD(DirectPlanarFallbackUploadsCurrentPixelsAcrossP010AndP210Changes) {
        GpuFixture g;
        const auto gpu = g.device->gpu;
        std::vector<uint16_t> luma(64*64), uv(64*64, 512u << 6);
        pl_tex textures[2]{};
        auto readGray = [&](int level, int chromaHeight) {
            std::fill(luma.begin(), luma.end(), static_cast<uint16_t>(level << 6));
            pl_frame image = g.input;
            image.num_planes = 2;
            image.repr = pl_color_repr_hdtv;
            Assert::IsTrue(UploadPlanarSource(gpu, 64, 64, chromaHeight,
                reinterpret_cast<const uint8_t*>(luma.data()),
                reinterpret_cast<const uint8_t*>(uv.data()), textures, image.planes));
            Assert::AreEqual(chromaHeight, image.planes[1].texture->params.h);
            Assert::IsTrue(pl_render_image(g.renderer, &image, &g.output, &pl_render_default_params));
            std::vector<uint8_t> pixels(64*64*4);
            pl_tex_transfer_params read{}; read.tex = g.target; read.ptr = pixels.data();
            Assert::IsTrue(pl_tex_download(gpu, &read));
            return pixels[0];
        };
        const auto bright = readGray(900, 32);
        const auto dark = readGray(64, 64);
        const auto restored = readGray(900, 32);
        const auto replaced = readGray(64, 32);
        for (auto& texture : textures) pl_tex_destroy(gpu, &texture);
        Assert::IsTrue(bright > 200 && dark < 40 && restored == bright && replaced == dark);
    }
    TEST_METHOD(RepeatReusesOnlyPlanesAndPreservesPerOutputMetadata) {
        GpuFixture g;g.Upload(97);
        ActivePictureFrameIdentity id{};id.transportGeneration=2;id.acceptedSequence=10;id.analysisDomainKey=7;
        SourceUploadBatch batch;batch.Store(id,g.device->gpu,64,64,g.input);
        pl_frame out=g.input;out.crop={1,2,60,61};out.color=pl_color_space_hdr10;out.num_planes=0;
        const pl_tex resources[]={g.source,nullptr};
        Assert::IsTrue(batch.Restore(true,id,g.device->gpu,64,64,resources,1,out));
        Assert::AreEqual(1,out.num_planes);Assert::IsTrue(out.planes[0].texture==g.source);
        Assert::AreEqual(2.0f,out.crop.y0);Assert::IsTrue(out.color.transfer==pl_color_space_hdr10.transfer);
        Assert::IsFalse(batch.Restore(false,id,g.device->gpu,64,64,resources,1,out));
    }
    TEST_METHOD(ChangedSourceDomainGeometryDeviceOrResourceCannotReuse) {
        GpuFixture g;ActivePictureFrameIdentity id{};id.transportGeneration=2;id.acceptedSequence=10;id.analysisDomainKey=7;
        SourceUploadBatch batch;batch.Store(id,g.device->gpu,64,64,g.input);
        auto out=g.input;const pl_tex resources[]={g.source,nullptr};
        auto changed=id;changed.acceptedSequence++;
        Assert::IsFalse(batch.Restore(true,changed,g.device->gpu,64,64,resources,1,out));
        changed=id;changed.analysisDomainKey++;
        Assert::IsFalse(batch.Restore(true,changed,g.device->gpu,64,64,resources,1,out));
        changed=id;changed.viewportGeneration++;
        Assert::IsFalse(batch.Restore(true,changed,g.device->gpu,64,64,resources,1,out));
        Assert::IsFalse(batch.Restore(true,id,nullptr,64,64,resources,1,out));
        Assert::IsFalse(batch.Restore(true,id,g.device->gpu,32,64,resources,1,out));
        Assert::IsFalse(batch.Restore(true,id,g.device->gpu,64,64,resources,2,out));
        const pl_tex replaced[]={g.target,nullptr};
        Assert::IsFalse(batch.Restore(true,id,g.device->gpu,64,64,replaced,1,out));
    }
    TEST_METHOD(FailedUploadAndNewBatchCannotReuseEarlierSource) {
        GpuFixture g;ActivePictureFrameIdentity id{};const pl_tex resources[]={g.source,nullptr};auto out=g.input;
        SourceUploadBatch batch;
        Assert::IsFalse(batch.Restore(true,id,g.device->gpu,64,64,resources,1,out));
        batch.Store(id,g.device->gpu,64,64,g.input);pl_frame incomplete{};incomplete.num_planes=2;
        incomplete.planes[0]=g.input.planes[0];batch.Store(id,g.device->gpu,64,64,incomplete);
        Assert::IsFalse(batch.Restore(true,id,g.device->gpu,64,64,resources,1,out));
    }
    TEST_METHOD(ReuseRendersSameRgbPixelsAcrossOutputs) {
        GpuFixture g;g.Upload(97);ActivePictureFrameIdentity id{};
        SourceUploadBatch batch;batch.Store(id,g.device->gpu,64,64,g.input);
        const pl_tex resources[]={g.source,nullptr};
        for(int i=0;i<3;++i) {
            auto out=g.input;out.num_planes=0;
            Assert::IsTrue(batch.Restore(true,id,g.device->gpu,64,64,resources,1,out));
            Assert::IsTrue(pl_render_image(g.renderer,&out,&g.output,&pl_render_default_params));
            std::vector<unsigned char> pixels(64*64*4);pl_tex_transfer_params read{};read.tex=g.target;read.ptr=pixels.data();
            Assert::IsTrue(pl_tex_download(g.device->gpu,&read));
            Assert::IsTrue(pixels[0]>=95&&pixels[0]<=99);
        }
    }
    TEST_METHOD(TwoPlaneReusePreservesChromaLayout) {
        GpuFixture g;g.CreateP010AlternatingChroma();ActivePictureFrameIdentity id{};
        SourceUploadBatch batch;batch.Store(id,g.device->gpu,64,64,g.p010Input);
        const pl_tex resources[]={g.luma,g.chroma};pl_frame out{};
        Assert::IsTrue(batch.Restore(true,id,g.device->gpu,64,64,resources,2,out));
        Assert::AreEqual(2,out.num_planes);Assert::IsTrue(out.planes[1].texture==g.chroma);
        Assert::AreEqual(2,out.planes[1].components);
        Assert::AreEqual(2,out.planes[1].component_mapping[1]);
    }
};
}
namespace VideoProcessorTest {
TEST_CLASS(TemporalCleanPacketGpuTests) { public:
    TEST_METHOD(UncleanSameCropNeighborCannotLeakIntoCleanSelectedPicture) {
        GpuFixture g;MotionConfig::Settings settings;
        settings.smoothMotion="always";settings.mixer="linear";settings.deinterlace="off";
        TemporalRenderer::PresentationGeometry geometry{};
        geometry.familyBase={0,0,64,64};geometry.sourceCrop={0,0,64,64};
        geometry.verifiedVisible={0,0,64,64};geometry.viewportEpoch=4;
        geometry.owner=1;geometry.valid=true;geometry.visibleSafe=true;geometry.cleaned=true;
        for(uint64_t sequence=1;sequence<=3;++sequence) {
            g.UploadComposition(sequence==2,0);
            g.temporal.Begin(settings,24,60,false,0,1,sequence,double(sequence-1)/24,false,true);
            Assert::IsTrue(g.temporal.CaptureComposition(g.device->gpu,g.cleanInput,nullptr,sequence));
            auto packet=geometry;if(sequence==3)packet.cleaned=false;
            Assert::IsTrue(g.temporal.AnnotatePresentation(sequence,packet));
        }
        g.temporal.outputPts=1.5/24;
        const auto isolated=g.Draw();
        Assert::IsTrue(isolated[0]>220,L"Unclean caption packet mixed into repaired current picture.");
        Assert::IsTrue(g.temporal.AnnotatePresentation(3,geometry));
        const auto mixed=g.Draw();
        Assert::IsTrue(mixed[0]<isolated[0]-30,L"Compatible cleaned picture should retain smooth motion.");
    }
};
}
