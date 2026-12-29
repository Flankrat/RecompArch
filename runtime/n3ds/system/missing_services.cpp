// SPDX-License-Identifier: GPL-3.0-or-later
#include "n3ds/system/missing_services.h"

#include <memory>
#include <utility>

#include "core/core.h"
#include "core/hle/ipc_helpers.h"
#include "core/hle/result.h"
#include "core/hle/service/service.h"
#include "core/hle/service/sm/sm.h"

namespace
{
// The New 3DS's video decoder (H.264 films) and picture converter. The console calls it "mvd:STD", with capitals, and so do
// programs (libctru's mvdstdInit). Azahar has a "mvd:std" that nobody asks for; its commands do nothing and say "done", which
// would leave a program with empty pictures. These say no
class VideoDecoder final : public Service::ServiceFramework<VideoDecoder>
{
public:
    explicit VideoDecoder(std::function<void()> asked) : ServiceFramework("mvd:STD", 1), m_asked(std::move(asked))
    {
        static const FunctionInfo functions[] = {
            { 0x0001, &VideoDecoder::Refuse, "Initialize" },         { 0x0002, &VideoDecoder::Refuse, "Shutdown" },
            { 0x0003, &VideoDecoder::Refuse, "CalculateWorkBufSize" }, { 0x0004, &VideoDecoder::Refuse, "CalculateImageSize" },
            { 0x0008, &VideoDecoder::Refuse, "ProcessNALUnit" },     { 0x0009, &VideoDecoder::Refuse, "ControlFrameRendering" },
            { 0x000A, &VideoDecoder::Refuse, "GetStatus" },          { 0x000B, &VideoDecoder::Refuse, "GetStatusOther" },
            { 0x001D, &VideoDecoder::Refuse, "GetConfig" },          { 0x001E, &VideoDecoder::Refuse, "SetConfig" },
            { 0x001F, &VideoDecoder::Refuse, "SetOutputBuffer" },    { 0x0021, &VideoDecoder::Refuse, "OverrideOutputBuffers" },
        };
        RegisterHandlers(functions);
    }

private:
    void Refuse(Kernel::HLERequestContext& ctx)
    {
        if (m_asked) std::exchange(m_asked, nullptr)();
        IPC::RequestBuilder answer(ctx, static_cast<u16>(ctx.CommandHeader().command_id.Value()), 1, 0);
        answer.Push(UnimplementedFunction(ErrorModule::MVD));
    }

    std::function<void()> m_asked;
};
}   // namespace

void n3ds::AddMissingServices(Core::System& system, std::function<void()> asked)
{
    std::make_shared<VideoDecoder>(std::move(asked))->InstallAsService(system.ServiceManager());
}
