#include "xkit/widget.h"
#include "xkit/dialog.h"
#include "xkit/translator.h"
#include "xkit/application.h"
#include "xkit/xbus_client.h"
#include "shared/protocol.h"
#include <cstdlib>
#include <memory>
#include <cstring>
#include <algorithm>
#include <iostream>
#include <vector>
#include <string>
#include <utility>
#include <functional>

using namespace fbx::xkit;
using namespace fbx::shared;

// ─── App entry ────────────────────────────────────────────────────────────────

struct ListedApp {
    std::string name;
    std::string identifier;
    std::string version;
};

// ─── Paginated ListApps ───────────────────────────────────────────────────────

static void list_apps_all(XBusClient* xbus, uint32_t page,
                           std::shared_ptr<std::vector<ListedApp>> out,
                           std::function<void(std::vector<ListedApp>)> done) {
    uint32_t page_req = page;
    xbus->Call("com.freebsdx.AppManager",
               static_cast<uint32_t>(AppManagerOpcode::ListApps),
               {reinterpret_cast<const uint8_t*>(&page_req), sizeof(page_req)},
               [xbus, out, done = std::move(done)](const XBusMessage& resp) mutable {
                   AppList list{};
                   std::memcpy(&list, resp.payload_, sizeof(list));

                   if (list.count_ == 1) {
                       ListedApp e;
                       e.name       = list.app_.name_;
                       e.identifier = list.app_.identifier_;
                       e.version    = list.app_.version_;
                       out->push_back(std::move(e));
                   }

                   if (list.has_more_) {
                       list_apps_all(xbus, list.page_ + 1, out, std::move(done));
                   } else {
                       done(std::move(*out));
                   }
               });
}

// What the desktop says of an install, in the person's language: it says it in English, some
// with a name or a path in it.
static std::string inWords(const std::string& s) {
    for (const char* form : {"{0} installed successfully.", "{0} uninstalled.", "Installing {0}…", "Removing {0}…", "Locating {0}…", "File not found: {0}", "App not found: {0}",
                             "Copy failed: {0}", "Removal failed: {0}", "Signature OK — {0}", "Signature verification failed: {0}", "Invalid or missing manifest.json in {0}",
                             "Key file not found: {0}", "Key imported: {0}", "Key not found: {0}"}) {
        const std::string f = form;
        const size_t at = f.find("{0}");
        const std::string before = f.substr(0, at), after = f.substr(at + 3);
        if (s.size() > before.size() + after.size() && s.starts_with(before) && s.ends_with(after))
            return fbx::xkit::trf(f, {s.substr(before.size(), s.size() - before.size() - after.size())});
    }
    return fbx::xkit::tr(s);
}

// A path as it's typed or pasted: without the blanks around it, and "~" is the home folder.
static std::string typedPath(std::string path) {
    path.erase(0, std::min(path.find_first_not_of(" \t\r\n"), path.size()));
    path.erase(path.find_last_not_of(" \t\r\n") + 1);
    const char* home = std::getenv("HOME");
    if (home && (path == "~" || path.starts_with("~/"))) path = home + path.substr(1);
    return path;
}

// ─── main ─────────────────────────────────────────────────────────────────────

int main() {
    // ── Mutable UI state ──────────────────────────────────────────────────
    auto status_label = std::make_shared<TextWidget>(fbx::xkit::tr("Ready."), textSize(TextRole::Body));
    status_label->setColor(ThemeRole::TextSecondary);

    auto progress_bar = std::make_shared<ProgressBarWidget>(0.0f);

    auto app_list_col = std::make_shared<FlexColumn>(
        std::vector<std::shared_ptr<Widget>>{
            std::make_shared<TextWidget>(fbx::xkit::tr("Loading…"), textSize(TextRole::Subtitle))});

    auto path_input = std::make_shared<TextInputWidget>("");
    path_input->setPlaceholder(fbx::xkit::tr("/path/to/App.xpkg"));

    // ── Rebuild the installed-apps column (called after list_apps_all) ────
    // Use shared_ptr-to-function so the lambda can capture itself.
    auto rebuild = std::make_shared<std::function<void()>>();
    // What became of an install: it stays said when the list is read again after it.
    auto outcome = std::make_shared<std::string>();

    *rebuild = [app_list_col, status_label, rebuild, outcome]() {
        auto* xbus = XApplication::getBus();
        if (!xbus) return;

        if (outcome->empty()) status_label->setText(fbx::xkit::tr("Refreshing…"));
        app_list_col->clearChildren();

        auto out = std::make_shared<std::vector<ListedApp>>();
        list_apps_all(xbus, 0, out,
            [app_list_col, status_label, rebuild, said = std::exchange(*outcome, {})](std::vector<ListedApp> apps) {
                app_list_col->clearChildren();
                // The person's own: the list has the system's too, and only the system's
                // may be called com.freebsdx. (they can't be removed; Settings > Apps resets them).
                std::erase_if(apps, [](const ListedApp& a) { return a.identifier.starts_with("com.freebsdx."); });

                if (apps.empty()) {
                    auto empty = std::make_shared<TextWidget>(fbx::xkit::tr("No apps installed."), textSize(TextRole::Subtitle));
                    empty->setColor(ThemeRole::TextSecondary);
                    app_list_col->addChild(empty);
                    status_label->setText(said.empty() ? fbx::xkit::tr("0 apps installed.") : said);
                    return;
                }

                for (size_t i = 0; i < apps.size(); ++i) {
                    std::string captured_id   = apps[i].identifier;
                    std::string captured_name = apps[i].name;

                    auto name_lbl = std::make_shared<TextWidget>(apps[i].name, textSize(TextRole::Subtitle));
                    auto ver_lbl  = std::make_shared<TextWidget>(
                        "v" + apps[i].version + "  •  " + apps[i].identifier, textSize(TextRole::Body));
                    ver_lbl->setColor(ThemeRole::TextSecondary);

                    auto info_col = std::make_shared<FlexColumn>(
                        std::vector<std::shared_ptr<Widget>>{name_lbl, ver_lbl});
                    info_col->setGap(3);

                    auto remove_btn = std::make_shared<ButtonWidget>(
                        std::make_shared<TextWidget>(fbx::xkit::tr("Remove"), textSize(TextRole::Body)),
                        [captured_id, captured_name, status_label, rebuild]() {
                          Dialog::confirm(fbx::xkit::trf("Uninstall {0}?", {captured_name}), "What it saved is kept, and is there again if you install it again.", "Remove", [=] {
                            auto* xbus = XApplication::getBus();
                            if (!xbus) return;
                            status_label->setText(fbx::xkit::trf("Removing {0}…", {captured_name}));
                            AppIdentifierRequest req{};
                            std::strncpy(req.identifier_, captured_id.c_str(),
                                         sizeof(req.identifier_) - 1);
                            xbus->Call("com.freebsdx.AppManager",
                                       static_cast<uint32_t>(AppManagerOpcode::Uninstall),
                                       {reinterpret_cast<const uint8_t*>(&req), sizeof(req)},
                                       [](const XBusMessage&) {
                                           // Progress arrives via broadcast
                                       });
                          });
                        });
                    remove_btn->setAccessibilityLabel(fbx::xkit::trf("Remove {0}", {captured_name}));

                    auto tile = std::make_shared<ListTileWidget>();
                    tile->setTitle(info_col).setTrailing(remove_btn);
                    app_list_col->addChild(tile);

                    if (i + 1 < apps.size())
                        app_list_col->addChild(std::make_shared<DividerWidget>(0.5f));
                }

                status_label->setText(!said.empty() ? said : fbx::xkit::trf(apps.size() == 1 ? "{0} app installed." : "{0} apps installed.", {std::to_string(apps.size())}));
            });
    };

    // ── Root layout ───────────────────────────────────────────────────────
    auto title = std::make_shared<TextWidget>(fbx::xkit::tr("App Manager"), textSize(TextRole::LargeTitle));
    title->setPadding(8);

    // ── Install section ───────────────────────────────────────────────────
    // (Its button, and Enter in the field.)
    const std::function<void()> install =
        [path_input = path_input.get(), status_label]() {
            auto* xbus = XApplication::getBus();
            if (!xbus) return;
            const std::string path = typedPath(path_input->text());
            if (path.empty()) {
                status_label->setText(fbx::xkit::tr("Enter a .xpkg or .xapp path first."));
                return;
            }
            AppInstallRequest req{};
            if (path.size() >= sizeof(req.path_)) {           // (cut short it'd be another file, or none)
                status_label->setText(fbx::xkit::tr("The path is too long. Move the file to a folder nearer the top."));
                return;
            }
            status_label->setText(fbx::xkit::tr("Requesting install…"));
            std::strncpy(req.path_, path.c_str(), sizeof(req.path_) - 1);
            xbus->Call("com.freebsdx.AppManager",
                       static_cast<uint32_t>(AppManagerOpcode::Install),
                       {reinterpret_cast<const uint8_t*>(&req), sizeof(req)},
                       [](const XBusMessage&) {
                           // ACK; real progress comes from broadcast
                       });
        };
    auto install_btn = std::make_shared<ButtonWidget>(
        std::make_shared<TextWidget>(fbx::xkit::tr("Install"), textSize(TextRole::Body)), install);
    path_input->setOnSubmit([install](const std::string&) { install(); });

    auto input_row = std::make_shared<FlexRow>(
        std::vector<std::shared_ptr<Widget>>{path_input, install_btn});
    input_row->setPadding(4);
    input_row->setGap(8);
    input_row->setCrossAxisAlignment(CrossAxisAlignment::Center);
    path_input->setFlexGrow(1.0f);

    auto install_header = std::make_shared<TextWidget>(fbx::xkit::tr("INSTALL"), textSize(TextRole::Body));
    install_header->setColor(ThemeRole::TextSecondary);
    install_header->setPadding(4);

    auto install_tile = std::make_shared<ListTileWidget>();
    install_tile
        ->setTitle(std::make_shared<TextWidget>(fbx::xkit::tr("Install from path"), textSize(TextRole::Subtitle)))
        .setSubtitle(input_row);

    auto s_install = std::make_shared<CardWidget>(
        std::make_shared<FlexColumn>(
            std::vector<std::shared_ptr<Widget>>{install_header, install_tile}));

    // ── Progress section ──────────────────────────────────────────────────
    auto progress_col = std::make_shared<FlexColumn>(
        std::vector<std::shared_ptr<Widget>>{status_label, progress_bar});
    progress_col->setPadding(4);
    progress_col->setGap(8);
    auto s_status = std::make_shared<CardWidget>(progress_col);

    // ── Installed apps section ────────────────────────────────────────────
    auto refresh_btn = std::make_shared<ButtonWidget>(
        std::make_shared<TextWidget>(fbx::xkit::tr("Refresh"), textSize(TextRole::Body)),
        [rebuild]() { if (*rebuild) (*rebuild)(); });

    auto installed_header = std::make_shared<TextWidget>(fbx::xkit::tr("INSTALLED APPS"), textSize(TextRole::Body));
    installed_header->setColor(ThemeRole::TextSecondary);
    installed_header->setPadding(4);

    auto header_row = std::make_shared<FlexRow>(
        std::vector<std::shared_ptr<Widget>>{installed_header,
            std::make_shared<Spacer>(1, 1, true), refresh_btn});
    header_row->setCrossAxisAlignment(CrossAxisAlignment::Center);

    auto s_apps = std::make_shared<CardWidget>(app_list_col);

    auto signing_status = std::make_shared<TextWidget>(fbx::xkit::tr("Loading signing policy…"), textSize(TextRole::Body));
    signing_status->setColor(ThemeRole::TextSecondary);

    auto keys_col = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{});

    auto require_switch = std::make_shared<SwitchWidget>(false);

    // Paginated key list loader
    auto load_keys_page = std::make_shared<std::function<void(uint32_t)>>();
    // Asked for twice at once (a key removed, and the news of it): the later one counts, or
    // every key would be there twice.
    auto reading = std::make_shared<uint32_t>(0);
    *load_keys_page = [keys_col, signing_status, load_keys_page, reading](uint32_t page) {
        auto* xbus = XApplication::getBus();
        if (!xbus) return;

        PkgKeyPageRequest req{};
        req.page_ = page;
        if (page == 0) ++*reading;
        xbus->Call("com.freebsdx.PackageSigning",
            static_cast<uint32_t>(PackageSigningOpcode::ListKeys),
            {reinterpret_cast<const uint8_t*>(&req), sizeof(req)},
            [keys_col, signing_status, load_keys_page, page, reading, mine = *reading](const XBusMessage& resp) {
                if (mine != *reading) return;
                PkgKeyListPage lp{};
                std::memcpy(&lp, resp.payload_, sizeof(lp));

                if (page == 0) {
                    keys_col->clearChildren();
                    if (lp.total_ == 0) {
                        auto empty = std::make_shared<TextWidget>(
                            fbx::xkit::tr("No trusted keys. Add keys with 'xpkg trust <pubkey>'."), textSize(TextRole::Body));
                        empty->setColor(ThemeRole::TextSecondary);
                        keys_col->addChild(empty);
                        signing_status->setText(fbx::xkit::tr("0 trusted keys"));
                        return;
                    }
                    signing_status->setText(fbx::xkit::trf(lp.total_ == 1 ? "{0} trusted key" : "{0} trusted keys", {std::to_string(lp.total_)}));
                }

                for (uint32_t i = 0; i < lp.count_; ++i) {
                    const PkgKeyEntry& ke = lp.entries_[i];
                    std::string fp   = ke.fingerprint_;
                    std::string name = ke.name_;
                    std::string type = ke.type_;

                    std::string type_label = (type == "ms") ? "[minisign]" : "[GPG]";
                    auto name_w = std::make_shared<TextWidget>(
                        name.empty() ? fp : name, textSize(TextRole::Subtitle));
                    auto meta_w = std::make_shared<TextWidget>(
                        type_label + "  " + fp, textSize(TextRole::Caption));
                    meta_w->setColor(ThemeRole::TextSecondary);

                    auto info_col = std::make_shared<FlexColumn>(
                        std::vector<std::shared_ptr<Widget>>{name_w, meta_w});
                    info_col->setGap(3);

                    // Remove button
                    auto rm_btn = std::make_shared<ButtonWidget>(
                        std::make_shared<TextWidget>(fbx::xkit::tr("Remove"), textSize(TextRole::Body)),
                        [fp, load_keys_page]() {
                          Dialog::confirm("Remove this key?", "Packages signed with it aren't trusted any more. To trust them again, the key has to be imported again.", "Remove", [=] {
                            auto* xbus = XApplication::getBus();
                            if (!xbus) return;
                            PkgKeyIdRequest req{};
                            std::strncpy(req.fingerprint_, fp.c_str(),
                                         sizeof(req.fingerprint_) - 1);
                            xbus->Call("com.freebsdx.PackageSigning",
                                static_cast<uint32_t>(PackageSigningOpcode::RemoveKey),
                                {reinterpret_cast<const uint8_t*>(&req), sizeof(req)},
                                [load_keys_page](const XBusMessage&) {
                                    if (*load_keys_page) (*load_keys_page)(0);
                                });
                          });
                        });
                    rm_btn->setAccessibilityLabel(fbx::xkit::trf("Remove {0}", {name.empty() ? fp : name}));

                    auto tile = std::make_shared<ListTileWidget>();
                    tile->setTitle(info_col).setTrailing(rm_btn);
                    keys_col->addChild(tile);
                    keys_col->addChild(std::make_shared<DividerWidget>(0.3f));
                }

                if (lp.has_more_) {
                    auto weak = std::weak_ptr<std::function<void(uint32_t)>>(load_keys_page);
                    if (auto fn = weak.lock()) (*fn)(page + 1);
                }
            });
    };

    // Import key by path input
    auto key_path_input = std::make_shared<TextInputWidget>("");
    key_path_input->setPlaceholder(fbx::xkit::tr("/path/to/key.pub"));
    const std::function<void()> import_key =
        [key_path_input = key_path_input.get(), signing_status, load_keys_page]() {
            auto* xbus = XApplication::getBus();
            if (!xbus) return;
            const std::string path = typedPath(key_path_input->text());
            if (path.empty()) {
                signing_status->setText(fbx::xkit::tr("Enter a .pub or .asc key file path first."));
                return;
            }
            PkgKeyImportRequest req{};
            if (path.size() >= sizeof(req.path_)) {
                signing_status->setText(fbx::xkit::tr("The path is too long. Move the file to a folder nearer the top."));
                return;
            }
            std::strncpy(req.path_, path.c_str(), sizeof(req.path_) - 1);
            xbus->Call("com.freebsdx.PackageSigning",
                static_cast<uint32_t>(PackageSigningOpcode::ImportKey),
                {reinterpret_cast<const uint8_t*>(&req), sizeof(req)},
                [signing_status, load_keys_page](const XBusMessage& resp) {
                    PkgSigningStatusResponse sr{};
                    std::memcpy(&sr, resp.payload_, sizeof(sr));
                    signing_status->setText(inWords(std::string(sr.message_, ::strnlen(sr.message_, sizeof(sr.message_)))));
                    if (sr.success_ && *load_keys_page) (*load_keys_page)(0);
                });
        };
    auto import_key_btn = std::make_shared<ButtonWidget>(
        std::make_shared<TextWidget>(fbx::xkit::tr("Import Key"), textSize(TextRole::Body)), import_key);
    key_path_input->setOnSubmit([import_key](const std::string&) { import_key(); });

    auto key_import_row = std::make_shared<FlexRow>(
        std::vector<std::shared_ptr<Widget>>{key_path_input, import_key_btn});
    key_import_row->setPadding(4);
    key_import_row->setGap(8);
    key_import_row->setCrossAxisAlignment(CrossAxisAlignment::Center);
    key_path_input->setFlexGrow(1.0f);

    // Policy switch row
    require_switch->setOnChanged([signing_status, me = std::weak_ptr(require_switch)](bool on) {
        auto* xbus = XApplication::getBus();
        if (!xbus) return;
        PkgSigningPolicy policy{};
        policy.require_signed_ = on ? 1u : 0u;
        policy.allow_unknown_  = on ? 0u : 1u;
        xbus->Call("com.freebsdx.PackageSigning",
            static_cast<uint32_t>(PackageSigningOpcode::SetPolicy),
            {reinterpret_cast<const uint8_t*>(&policy), sizeof(policy)},
            [signing_status, me, on](const XBusMessage& answer) {
                PkgSigningStatusResponse said{};
                std::memcpy(&said, answer.payload_, sizeof(said));
                said.message_[sizeof(said.message_) - 1] = '\0';
                if (!said.success_) {              // (not kept: it's as it was)
                    if (const auto sw = me.lock()) sw->setValue(!on);
                    signing_status->setText(fbx::xkit::tr(said.message_));
                    return;
                }
                signing_status->setText(on
                    ? fbx::xkit::tr("Unsigned packages will be rejected.")
                    : fbx::xkit::tr("Unsigned packages allowed (warning only)."));
            });
    });

    auto switch_label = std::make_shared<TextWidget>(fbx::xkit::tr("Require signed packages"), textSize(TextRole::Subtitle));
    auto policy_row = std::make_shared<FlexRow>(
        std::vector<std::shared_ptr<Widget>>{switch_label,
            std::make_shared<Spacer>(1, 1, true), require_switch});
    policy_row->setPadding(4);
    policy_row->setCrossAxisAlignment(CrossAxisAlignment::Center);

    auto signing_header_row = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{
        std::make_shared<TextWidget>(fbx::xkit::tr("PACKAGE SIGNING"), textSize(TextRole::Body)),
        std::make_shared<Spacer>(1, 1, true),
        std::make_shared<TextWidget>(fbx::xkit::tr("xpkg sign/verify/trust"), textSize(TextRole::Caption))
    });

    auto s_signing = std::make_shared<CardWidget>(std::make_shared<FlexColumn>(
        std::vector<std::shared_ptr<Widget>>{
            signing_status,
            std::make_shared<Spacer>(1, 6),
            policy_row,
            std::make_shared<DividerWidget>(0.4f),
            std::make_shared<Spacer>(1, 4),
            std::make_shared<TextWidget>(fbx::xkit::tr("TRUSTED KEYS"), textSize(TextRole::Caption)),
            std::make_shared<Spacer>(1, 4),
            std::make_shared<ScrollViewWidget>(keys_col),
            std::make_shared<Spacer>(1, 8),
            key_import_row,
        }));

    // ── Root layout ───────────────────────────────────────────────────────────

    auto content = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{
        title,
        std::make_shared<Spacer>(1, 12),
        s_install,
        std::make_shared<Spacer>(1, 8),
        s_status,
        std::make_shared<Spacer>(1, 8),
        header_row,
        std::make_shared<Spacer>(1, 4),
        s_apps,
        std::make_shared<Spacer>(1, 8),
        signing_header_row,
        std::make_shared<Spacer>(1, 4),
        s_signing,
        std::make_shared<Spacer>(1, 24),
    });
    content->setPadding(20);

    auto root = std::make_shared<ScrollViewWidget>(content);

    return XApplication::Run(root, "/tmp/freebsdx.sock", true, false,
        [rebuild, outcome, status_label, progress_bar, load_keys_page, require_switch, signing_status](XBusClient& xbus) {
            XApplication::setTitle(fbx::xkit::tr("App Manager"));

            // Initial load
            if (*rebuild) (*rebuild)();

            // Load catalog on startup
            // Load signing policy and key list on startup
            xbus.Call("com.freebsdx.PackageSigning",
                static_cast<uint32_t>(PackageSigningOpcode::GetPolicy),
                {}, [require_switch, signing_status](const XBusMessage& resp) {
                    PkgSigningPolicy policy{};
                    std::memcpy(&policy, resp.payload_, sizeof(policy));
                    require_switch->setValue(policy.require_signed_ != 0);
                    signing_status->setText(policy.require_signed_
                        ? fbx::xkit::tr("Unsigned packages will be rejected.")
                        : fbx::xkit::tr("Unsigned packages allowed (warning only)."));
                });
            if (*load_keys_page) (*load_keys_page)(0);

            // Broadcast handler
            xbus.OnBroadcast([rebuild, outcome, status_label, progress_bar, load_keys_page, require_switch,
                               signing_status](const XBusMessage& msg) {

                if (std::strcmp(msg.service_name_, "com.freebsdx.PackageSigning") == 0) {
                    if (msg.opcode_ == static_cast<uint32_t>(PackageSigningOpcode::SigningChanged)) {
                        // Reload keys and policy
                        if (*load_keys_page) (*load_keys_page)(0);
                        auto* xbus2 = XApplication::getBus();
                        if (xbus2) {
                            xbus2->Call("com.freebsdx.PackageSigning",
                                static_cast<uint32_t>(PackageSigningOpcode::GetPolicy),
                                {}, [require_switch, signing_status](const XBusMessage& resp) {
                                    PkgSigningPolicy p{};
                                    std::memcpy(&p, resp.payload_, sizeof(p));
                                    require_switch->setValue(p.require_signed_ != 0);
                                    signing_status->setText(p.require_signed_
                                        ? fbx::xkit::tr("Unsigned packages will be rejected.")
                                        : fbx::xkit::tr("Unsigned packages allowed (warning only)."));
                                });
                        }
                    }
                    return;
                }

                if (std::strcmp(msg.service_name_, "com.freebsdx.AppManager") != 0) return;

                if (msg.opcode_ != static_cast<uint32_t>(AppManagerOpcode::InstallProgress)) return;

                AppInstallProgress prog{};
                std::memcpy(&prog, msg.payload_, sizeof(prog));

                status_label->setText(inWords(std::string(prog.message_, ::strnlen(prog.message_, sizeof(prog.message_)))));
                progress_bar->setValue(static_cast<float>(prog.percent_) / 100.0f);

                // On success (1) or error (2), refresh the list.
                if (prog.status_ == 1 || prog.status_ == 2) {
                    *outcome = inWords(std::string(prog.message_, ::strnlen(prog.message_, sizeof(prog.message_))));
                    if (*rebuild) (*rebuild)();
                }
            });
        });
}
