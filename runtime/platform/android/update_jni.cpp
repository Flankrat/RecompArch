// SPDX-License-Identifier: GPL-3.0-or-later
// The app's update check (Updater.kt) in a build with update keys: the same check as the desktop
// hub's (update/check.h), on the caller's thread.
#include "android.h"
#include "../../log.h"
#include "../../net/http.h"
#include "../../update/check.h"
#include "../../version.h"

#include <jni.h>

#include <ctime>
#include <vector>

// NativeLibrary.updateCheck: [] in a build without update keys (the app then goes by GitHub's list),
// ["error", why], ["none"], or ["offer", version, title, notes, commit, size, SHA-256, address...]
extern "C" JNIEXPORT jobjectArray JNICALL Java_io_github_flankrat_recomparch_NativeLibrary_updateCheck(JNIEnv* env, jclass, jboolean manual)
{
    std::vector<std::string> out;
    if (!update::BuiltInKeys().empty())
    {
        const std::filesystem::path file = Android_AppDir() / "update_state.json";
        const update::State state = update::LoadState(file);
        const update::Decision d = update::AskAddresses(
            update::AddressesFor(state), update::BuiltInKeys(), state, (uint64_t)std::time(nullptr), manual,
            [](const std::string& url, std::string& body, std::string& error) { return Http_Get(url, body, error); });
        for (const std::string& note : d.notes) LOG_WARN("update check: {}", note);
        if (!update::SaveState(file, d.state)) LOG_WARN("update check: cannot write update_state.json");
        // the app's version name has no "v" in front (tools/package_android.sh)
        std::string ours = g_version;
        if (!ours.starts_with('v')) ours = "v" + ours;
        const update::FileRecord* apk = d.manifest.Find(update::kPlatform, "apk");
        if (d.outcome != update::Outcome::Good) out = { "error", d.message };
        else if (!apk || update::OfferFor(d.manifest, ours, g_versionCommit, 0) == update::Offer::None) out = { "none" };
        else
        {
            out = { "offer", d.manifest.version, d.manifest.title, update::ChangesSince(d.manifest, ours), d.manifest.commit,
                    std::to_string(apk->size), apk->sha256 };
            for (const update::Address& a : d.addresses) out.push_back(update::FileUrl(a, d.manifest.version, apk->name));
        }
    }
    jobjectArray array = env->NewObjectArray((jsize)out.size(), env->FindClass("java/lang/String"), nullptr);
    for (jsize i = 0; i < (jsize)out.size(); i++)
    {
        jstring s = Android_NewString(env, out[i]);
        env->SetObjectArrayElement(array, i, s);
        env->DeleteLocalRef(s);
    }
    return array;
}
