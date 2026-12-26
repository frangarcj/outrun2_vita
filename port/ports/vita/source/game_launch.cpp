#include "game_launch.hpp"
#include "scene_presenter.hpp"
#include "runtime/game_host.hpp"
#include "system/exe_image.hpp"
#include "system/files.hpp"
#include <cstdio>
#include <exception>
#include <memory>
#include <tuple>
#include <utility>
#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#ifdef OR2_VITA_LIBPERF
#include "perf_cycles.hpp"
#endif

namespace outrun::vita {
namespace {
namespace pf = platform;
namespace rt = runtime;
void report(const StatusLine& out, const std::string& text) { if (out) out(text); }
LaunchResult validate(const std::string& root, pf::RetailAssetStore& store,
                      std::vector<std::uint8_t>& image, const StatusLine& status) {
    if (root.empty()) return {2,"game-root","No game directory supplied",0};
    std::string path,error;
    pf::ExeSource source = pf::ExeSource::Missing;
    report(status,"Checking the executable against r4dius's required SHA-256 ranges");
    // Always validate source bytes. Do not change headers, trust a filename or
    // install an unchecked image from a cache supplied by another build.
    if (!pf::exe_image_find_source(root,image,path,&source,&error))
        return {18,"exe-image",error,0};
    report(status,"Executable verified: "+path);
    if (!pf::retail_asset_store_open(store,root,&error)) return {2,"retail-root",error,0};
    return {0,"preflight","Executable ranges and retail root accepted",0};
}
struct SessionGuard {
    rt::GameHost& host;
    pf::NativeRuntimeContext& context;
    rt::FrontendSession& frontend;
    bool attempted{};
    ~SessionGuard() {
        // Stop readers before any widget/audio state they borrow is destroyed.
        rt::audio_thread().stop();
        rt::audio_main_release();
        if (attempted) rt::close_frontend(host,context,frontend);
        host.pc_scene.reset();
        host.presenter = nullptr;
    }
};
class CheckedFrameSink final : public FrameSink {
public:
    CheckedFrameSink(FrameSink& sink,RuntimeClock& clock,rt::GameHost& host,std::uint64_t limit)
        :sink_(sink),clock_(clock),host_(host),limit_(limit){}
    bool present(const RgbaFrame& frame,std::string& error) override {
        return present_impl(&frame,error);
    }
    bool present_accelerated(std::string& error) override {
        return present_impl(nullptr,error);
    }
private:
    bool present_impl(const RgbaFrame* frame,std::string& error) {
        if (!host_.unhandled_callbacks.empty()) {
            const auto call=host_.unhandled_callbacks.begin()->first;
            char text[128];
            std::snprintf(text,sizeof text,"Unhandled platform event %u callback %08x",
                          unsigned(call>>32u),unsigned(call&0xffffffffu));
            error=text;
            return false;
        }
        if (host_.music_failures) {
            error=host_.music_error.empty()?"Music playback failed":host_.music_error;
            return false;
        }
        if (host_.runtime) {
            const auto& r=*host_.runtime;
            const auto& f=r.event_function36;
            const std::uint32_t missing[]{f.frontend_last_missing_key,f.frontend_last_missing_action,
                                         f.frontend_ui_missing_pc,f.title_last_missing_service,r.start_mode.scene_owner_fault};
            for (const auto value:missing) if (value && value!=UINT32_MAX) {
                char text[128];
                std::snprintf(text,sizeof text,"Unimplemented frontend/title/START service %08x in mode %u",
                              unsigned(value),unsigned(r.mode_state.current));
                error=text;
                return false;
            }
        }
        if (!host_.race_effects_unplayed.empty()) {
            char text[96];
            std::snprintf(text,sizeof text,"Unsupported race sound effect %08x",unsigned(host_.race_effects_unplayed.begin()->first));
            error=text;
            return false;
        }
        if (host_.pc_scene) {
            const auto& scene=*host_.pc_scene;
            if (!scene.last_error.empty() || scene.renderer_init_gaps || scene.environment_unanswered || scene.texture_swap_failures ||
                !scene.unported_displays.empty() || !scene.unported_leaves.empty()) {
                error="Incomplete PC scene: "+rt::pc_scene_summary(host_)+" "+scene.last_error;
                return false;
            }
        }
        if (frame ? !sink_.present(*frame,error) : !sink_.present_accelerated(error)) return false;
        if (limit_ && ++frames_>=limit_) clock_.request_exit();
        return true;
    }
private:
    FrameSink& sink_;
    RuntimeClock& clock_;
    rt::GameHost& host_;
    std::uint64_t limit_,frames_{};
};
}
LaunchResult preflight_game(const std::string& root, const StatusLine& status) {
    try {
        platform::RetailAssetStore store;
        std::vector<std::uint8_t> image;
        return validate(root,store,image,status);
    } catch (const std::exception& e) { return {19,"preflight-exception",e.what(),0}; }
}
LaunchResult launch_game(const LaunchOptions& options, RuntimeClock& clock, FrameSink& sink,
                         runtime::AudioOutput& audio, std::function<runtime::PadSnapshot()> read_pad,
                         const StatusLine& status) {
    try {
        pf::RetailAssetStore retail;
        std::vector<std::uint8_t> image;
        auto checked = validate(options.game_root,retail,image,status);
        if (checked.code) return checked;
        if (options.state_root.empty() || options.state_root == options.game_root)
            return {2,"state-root","Use a separate writable directory for port state",0};
        if (!pf::make_directory(options.state_root))
            return {2,"state-root","Cannot create the port state directory",0};
        rt::home() = options.state_root;
        rt::profile_collection_enabled() = options.collect_profiles;
        pf::pc_perf_enabled() = false;
        report(status,options.collect_profiles ? "Development profiling: enabled" : "Development profiling: disabled");
        rt::product() = {"OutRun Vita experimental CPU launcher","OutRunVita.log"};
        pf::exe_image_install(std::move(image));
        // The context's constructors read EXE-owned tables: never construct it
        // before validation/install, and keep these large records off Vita's stack.
        report(status,"Constructing the shared runtime context");
        auto context = std::make_unique<pf::NativeRuntimeContext>();
        auto host = std::make_unique<rt::GameHost>();
        auto data = std::make_unique<rt::GameData>();
        auto frontend = std::make_unique<rt::FrontendSession>();
        CheckedFrameSink limited_sink(sink,clock,*host,options.max_frames);
        ScenePresenter presenter(limited_sink,640,480,options.device_factory);
        SessionGuard cleanup{*host,*context,*frontend};
        host->runtime = context.get(); host->presenter = &presenter;
        // Use upstream's platform PcInputDevice path. Its alternative fake
        // DirectInput joystick defaults bind pedals to ZL/ZR, absent on Vita;
        // map_pad's platform path supplies Cross/Circle as digital pedals.
        host->pc_input_layer = false;
#if defined(__vita__) && defined(OR2_VITA_WIDESCREEN)
        host->widescreen = true;
#endif
        host->audio_output = &audio; host->save_directory = options.state_root+"/SaveGame";
#ifdef __vita__
        // Keep Ogg Vorbis decode/mixing off Core 0 (Game Thread) on Core 1 (which has ~5 ms/frame headroom).
        // Slightly higher priority than Stage 1 lets AudioThread preempt Stage 1 the instant Core 0
        // releases audio_mutex() before render_frame(), finishing well before Core 0 re-acquires it.
        host->audio_thread_setup = [] {
            sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF, SCE_KERNEL_CPU_MASK_USER_1);
            sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 152);
        };
        // Files of the next stretch of road are read and decompressed below every
        // other thread's priority, on whichever core has time left.
        pf::retail_asset_loader_start([] {
            sceKernelChangeThreadCpuAffinityMask(SCE_KERNEL_THREAD_ID_SELF, SCE_KERNEL_CPU_MASK_USER_ALL);
            sceKernelChangeThreadPriority(SCE_KERNEL_THREAD_ID_SELF, 180);
        });
#endif
        host->read_pad = std::move(read_pad);
        host->sample_status = [&,previous=std::make_tuple(UINT32_MAX,UINT32_MAX,UINT32_MAX,UINT32_MAX)]
            (const pf::NativeInputState&,std::uint64_t,std::uint64_t,std::uint64_t) mutable {
            const auto& r=*context;
            const auto& f=r.event_function36;
            const auto current=std::make_tuple(r.mode_state.current,f.state2_selector_child_state,
                                               r.start_mode.stage,f.frontend_ui_missing_pc);
            if (current==previous) return;
            previous=current;
            char line[256];
            std::snprintf(line,sizeof line,"Checkpoint frame=%llu mode=%u frontend-child=%u START=%u ui-missing=%08x",
                static_cast<unsigned long long>(presenter.frames()),unsigned(r.mode_state.current),
                unsigned(f.state2_selector_child_state),unsigned(r.start_mode.stage),unsigned(f.frontend_ui_missing_pc));
            report(status,line);
        };
        host->platform_keys = [&clock](std::uint64_t held,std::uint64_t) {
            constexpr auto chord = rt::PadPlus|rt::PadMinus;
            if ((held&chord)==chord) clock.request_exit();
        };
        std::string error; std::uint32_t code = 0; const char* phase = nullptr;
        report(status,"Loading the original game data");
        if (!rt::load_game_data(*context,retail,options.game_root,*data,status,code,phase,error))
            return {code?int(code):3,phase?phase:"game-data",error,0};
        pf::FrontendPreviewPack loading;
        if (!pf::parse_frontend_preview_pack(data->start_loading.data(),data->start_loading.size(),loading,&error))
            return {5,"start-loading-pack",error,0};
        if (!presenter.load_start_loading(std::move(loading)))
            return {5,"start-loading-presenter",presenter.error(),0};
        if (!rt::bind_frontend_timing(context->event_function36.frontend_sprites,*data))
            return {5,"frontend-timing","Authored sprite timing rejected",0};
        presenter.bind_sprites(context->event_function36.frontend_sprites);
        rt::RuntimeBinding binding;
        binding.platform = clock.binding();
        if (!rt::bind_runtime(*host,*context,binding))
            return {6,"bind-runtime","Initial mode request rejected",0};
        rt::attach_pc_scene(*host,*context,retail,presenter.device());
        cleanup.attempted = true;
        if (!rt::open_frontend(*host,*context,retail,&data->fonts,*frontend,phase,error))
            return {6,phase?phase:"frontend",error,0};
        report(status,options.device_factory?"Entering GameHost with the injected GPU rasterizer":"Entering GameHost with the reference CPU scene renderer");
        const auto rc = pf::run_native_runtime(*context,binding.services);
        if (!presenter.error().empty()) return {5,"presenter",presenter.error(),presenter.frames()};
        if (host->render_failed) return {5,"game-host","The shared host reported a frame/service failure: "+host->movie_error,presenter.frames()};
        if (clock.last_error()<0) return {7,"kernel-clock",std::to_string(clock.last_error()),presenter.frames()};
        if (rt::audio_thread().failed) return {8,"audio-mixer","The shared mixer reported failure",presenter.frames()};
        std::lock_guard<std::recursive_mutex> audio_lock(rt::audio_mutex());
        const auto detail=rt::pc_scene_summary(*host)+" music_starts="+std::to_string(host->music_starts)+
            " music_frames="+std::to_string(host->menu_audio.music().stats.frames)+
            " audio_submitted="+std::to_string(audio.submitted_frames());
        return {int(rc),"runtime-exit",detail,presenter.frames()};
    } catch (const std::exception& e) { return {19,"launch-exception",e.what(),0}; }
}
}
