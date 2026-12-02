/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/StringBuilder.h>
#include <AK/Utf16StringBuilder.h>
#include <LibGC/Heap.h>
#include <LibGC/Root.h>
#include <LibJS/Console.h>
#include <LibJS/Runtime/ConsoleObject.h>
#include <LibJS/Runtime/Error.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Runtime/VM.h>
#include <LibJS/ScriptCompilation.h>
#include <LibJS/SourceCode.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Intrinsics.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/Extensions/ContentScripts.h>
#include <LibWeb/Extensions/ExtensionContext.h>
#include <LibWeb/Fetch/Infrastructure/HTTP/Requests.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/ExceptionReporter.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>
#include <LibWebCommon/Extensions/WebAccessibleResources.h>

namespace Web::Extensions {

static Vector<Extension>& extensions()
{
    static auto& extensions = *new Vector<Extension>;
    return extensions;
}

bool request_bypasses_content_security_policy(Fetch::Infrastructure::Request const& request)
{
    auto const& url = request.current_url();
    if (url.scheme() != "chrome-extension"sv || !has_extensions())
        return false;

    auto id = url.serialized_host();
    Extension const* extension = nullptr;
    for (auto const& candidate : extensions()) {
        if (candidate.id == id)
            extension = &candidate;
    }
    if (!extension)
        return false;

    // NB: A navigation request's origin is still "client" when the policy is asked about it.
    Optional<URL::Origin> requesting_origin;
    if (auto const* origin = request.origin().get_pointer<URL::Origin>())
        requesting_origin = *origin;
    else if (auto const& client = request.client_snapshot())
        requesting_origin = client->origin;

    // NB: A path that names no file of an extension is refused by the UI process anyway, and the page's policy applies.
    auto path = ResourcePath::from_url_path(url.serialize_path());
    if (!path.has_value())
        return false;
    return is_web_accessible_resource(extension->manifest, *path, requesting_origin);
}

static Extension const* extension_with_id(StringView id);

bool request_bypasses_cors(Fetch::Infrastructure::Request const& request)
{
    if (!has_extensions())
        return false;

    Optional<URL::Origin> origin;
    if (auto const* request_origin = request.origin().get_pointer<URL::Origin>())
        origin = *request_origin;
    else if (auto const& client = request.client_snapshot())
        origin = client->origin;
    if (!origin.has_value() || origin->is_opaque() || origin->scheme() != "chrome-extension"sv)
        return false;

    auto const* extension = extension_with_id(origin->host().serialize());
    if (!extension)
        return false;

    auto const& url = request.current_url();
    return extension->access.has_host_access(url);
}

bool has_extensions()
{
    return !extensions().is_empty();
}

bool is_running_in_an_isolated_world(JS::VM& vm)
{
    if (!has_extensions() || !vm.has_running_execution_context())
        return false;
    auto* realm = vm.current_realm();
    if (!realm)
        return false;
    auto* host_defined = as_if<Bindings::HostDefined>(realm->host_defined().ptr());
    return host_defined && host_defined->wrapper_world->type() == Bindings::WrapperWorld::Type::Extension;
}

static Vector<String> strings_of(JsonObject const& object, StringView key)
{
    Vector<String> strings;
    if (auto array = object.get_array(key); array.has_value()) {
        for (auto const& value : array->values()) {
            if (value.is_string())
                strings.append(value.as_string());
        }
    }
    return strings;
}

static RunAt run_at_from_string(StringView run_at)
{
    if (run_at == "document_start"sv)
        return RunAt::DocumentStart;
    if (run_at == "document_end"sv)
        return RunAt::DocumentEnd;
    return RunAt::DocumentIdle;
}

ErrorOr<void> set_extensions_from_json(StringView json)
{
    auto parsed = TRY(JsonParser::parse(json));
    if (!parsed.is_array())
        return Error::from_string_literal("Extensions must be a JSON array");

    Vector<Extension> new_extensions;
    for (auto const& extension_value : parsed.as_array().values()) {
        if (!extension_value.is_object())
            return Error::from_string_literal("Each extension must be a JSON object");
        auto const& extension_object = extension_value.as_object();

        Extension extension;
        extension.id = extension_object.get_string("id"sv).value_or({});
        extension.manifest_json = extension_object.get_string("manifest"sv).value_or("{}"_string);
        if (auto manifest = JsonParser::parse(extension.manifest_json); !manifest.is_error() && manifest.value().is_object())
            extension.manifest = manifest.value().as_object();

        if (auto content_scripts = extension_object.get_array("content_scripts"sv); content_scripts.has_value()) {
            for (auto const& content_script_value : content_scripts->values()) {
                if (!content_script_value.is_object())
                    continue;
                auto const& content_script_object = content_script_value.as_object();

                // NB: An exclusion that does not parse would exclude nothing, so a script with one does not run at all.
                auto matcher = ContentScriptMatcher::from_json(content_script_object);
                if (matcher.is_error()) {
                    dbgln("Extension {}: not running a content script whose exclude_matches do not all parse", extension.id);
                    continue;
                }

                ContentScript content_script;
                content_script.matcher = matcher.release_value();
                content_script.run_at = run_at_from_string(content_script_object.get_string("run_at"sv).value_or({}));
                content_script.css = Utf16String::from_utf8(content_script_object.get_string("css"sv).value_or({}));

                if (auto js = content_script_object.get_array("js"sv); js.has_value()) {
                    for (auto const& file_value : js->values()) {
                        if (!file_value.is_object())
                            continue;
                        auto const& file_object = file_value.as_object();
                        content_script.js.append({
                            .path = file_object.get_string("path"sv).value_or({}),
                            .source = Utf16String::from_utf8(file_object.get_string("source"sv).value_or({})),
                        });
                    }
                }

                extension.content_scripts.append(move(content_script));
            }
        }

        extension.access = ExtensionAccess::from(extension.id, extension.manifest, strings_of(extension_object, "granted_origins"sv), extension_object.get_bool("file_access"sv).value_or(false));
        extension.messages_json = extension_object.get_string("messages"sv).value_or("{}"_string);
        extension.ui_locale = extension_object.get_string("ui_locale"sv).value_or("en"_string);

        new_extensions.append(move(extension));
    }

    extensions() = move(new_extensions);
    return {};
}

InjectionTarget injection_target_for(DOM::Document const& document)
{
    auto navigable = document.navigable();

    // NB: Only the ancestors whose documents are in this process can be seen from it.
    Vector<FrameInfo> ancestors;
    for (auto frame = navigable ? navigable->parent() : nullptr; frame; frame = frame->parent()) {
        auto* local_frame = as_if<HTML::LocalNavigable>(frame.ptr());
        if (!local_frame || !local_frame->active_document())
            break;
        ancestors.append({ local_frame->active_document()->url(), local_frame->active_document()->origin() });
    }
    auto ancestor = [&ancestors](size_t depth) -> Optional<FrameInfo> {
        if (depth == 0 || depth > ancestors.size())
            return {};
        return ancestors[depth - 1];
    };

    InjectionTarget target {
        .url = document.url(),
        .origin = document.origin(),
        .url_for_matching = url_for_matching({ document.url(), document.origin() }, true, move(ancestor)),
        .top_level_url = document.url(),
        .top_level_origin = document.origin(),
        .is_top_level = navigable && navigable->is_top_level_traversable(),
    };
    if (document.window()) {
        auto const& settings = document.relevant_settings_object();
        if (settings.top_level_creation_url.has_value())
            target.top_level_url = *settings.top_level_creation_url;
        if (settings.top_level_origin.has_value())
            target.top_level_origin = *settings.top_level_origin;
    }
    return target;
}

static bool content_script_matches(DOM::Document const& document, Extension const& extension, ContentScript const& content_script)
{
    if (!document.navigable())
        return false;
    return Extensions::content_script_matches(content_script.matcher, extension.access, injection_target_for(document));
}

static void run_script_in_realm(JS::Realm& realm, HTML::EnvironmentSettingsObject& settings, String const& filename, Utf16String source)
{
    auto display_filename = Utf16String::from_utf8(filename);
    auto source_code = JS::SourceCode::create(display_filename, source);
    auto parsed = JS::ParsedProgram::parse(move(source), JS::ProgramType::Script, 1);
    auto script = JS::create_script(move(parsed), move(source_code), realm, filename, nullptr);
    if (script.is_error()) {
        dbgln("Extensions: Failed to parse content script {}: {}", filename, script.error().first().to_utf16_string());
        return;
    }

    HTML::prepare_to_run_script(settings);
    auto result = realm.vm().run(*script.value());
    if (result.is_error())
        HTML::report_an_exception(realm.global_object(), result.error_value());
    HTML::clean_up_after_running_script(settings);
}

// Creates the isolated world of extension in document: a realm whose global object is a wrapper of document's Window
// in a wrapper world of its own.
static GC::Ref<JS::Realm> create_isolated_world(DOM::Document& document)
{
    auto& window = *document.window();
    auto& window_realm = HTML::relevant_realm(window);
    auto& vm = Bindings::main_thread_vm();

    GC::Ptr<JS::HostObject> global_object;
    auto execution_context = Bindings::create_a_new_javascript_realm(
        vm,
        HTML::CrossOriginIsolationMode::None,
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            global_object = Bindings::create_global_object_wrapper(realm, GC::Ref<HTML::Window> { window });
            return global_object.as_nonnull();
        },
        [&](JS::Realm&) -> GC::Ref<JS::Object> {
            return global_object.as_nonnull();
        });

    auto& realm = *execution_context->realm();
    auto intrinsics = realm.create<Bindings::Intrinsics>(realm);
    auto wrapper_world = vm.heap().allocate<Bindings::WrapperWorld>(Bindings::WrapperWorld::Type::Extension);
    realm.set_host_defined(vm.heap().allocate<Bindings::HostDefined>(intrinsics, wrapper_world, window_realm));
    Bindings::cache_global_object_wrapper(realm);

    // The members of Window are defined on its wrapper once the realm has its intrinsics, as for the realm of the page.
    MUST(Bindings::initialize_window_web_interfaces(window, realm));

    // What the extension logs goes where the page's own logging goes.
    if (auto console_client = document.console_client())
        realm.intrinsics().console_object()->console().set_client(*console_client);
    return realm;
}

static JS::Realm& isolated_world_for(DOM::Document& document, Extension const& extension)
{
    if (auto context = document.extension_context(extension.id))
        return context->realm();
    auto realm = create_isolated_world(document);
    document.set_extension_context(extension.id, ExtensionContext::create(document, realm, extension, ExtensionContext::Type::ContentScript));
    return realm;
}

static Extension const* extension_with_id(StringView id)
{
    for (auto const& extension : extensions()) {
        if (extension.id == id)
            return &extension;
    }
    return nullptr;
}

// The pages of an extension, such as its background page, get the extension APIs in their own realm, as long as they have
// the extension's origin. The pages its manifest lists as sandboxed have an opaque origin, and get none, as in Chromium.
// https://developer.chrome.com/docs/extensions/reference/manifest/sandbox
static void set_up_extension_page(DOM::Document& document)
{
    auto const& url = document.url();
    if (url.scheme() != "chrome-extension"sv)
        return;
    auto const& origin = document.origin();
    if (origin.is_opaque() || origin.scheme() != "chrome-extension"sv || origin.host().serialize() != url.serialized_host())
        return;
    auto const* extension = extension_with_id(url.serialized_host());
    if (!extension || document.extension_context(extension->id))
        return;

    auto& realm = HTML::relevant_realm(*document.window());
    document.set_extension_context(extension->id, ExtensionContext::create(document, realm, *extension, ExtensionContext::Type::ExtensionPage));
}

// Extensions run in the documents that browsing contexts show, not in those that an SVG image is decoded into.
static bool may_run_extensions_in(DOM::Document const& document)
{
    return document.window() && !document.is_decoded_svg();
}

// Whether an extension's scripts and styles may enter document at all, whatever asks for it.
static bool may_inject_into(DOM::Document const& document, Extension const& extension)
{
    return may_run_extensions_in(document) && !is_restricted_for_injection(injection_target_for(document), extension.id);
}

enum class World : u8 {
    Isolated,
    Main,
};

// The realm an extension's code runs in, in a world of document, or null if the extension's code may not enter it. Every
// piece of code an extension supplies, from content scripts or chrome.scripting, gets its realm here.
static JS::Realm* realm_for_extension_code(DOM::Document& document, Extension const& extension, World world)
{
    if (!may_inject_into(document, extension)) {
        dbgln("Extension {}: refusing to run code in {}", extension.id, document.url());
        return nullptr;
    }
    if (world == World::Main)
        return &HTML::relevant_realm(*document.window());
    return &isolated_world_for(document, extension);
}

static void run_content_scripts_at(DOM::Document& document, RunAt run_at)
{
    for (auto const& extension : extensions()) {
        for (auto const& content_script : extension.content_scripts) {
            if (content_script.run_at != run_at || content_script.js.is_empty())
                continue;
            if (!content_script_matches(document, extension, content_script))
                continue;

            // The document may have gone away while an earlier script ran.
            if (!document.window() || !document.navigable())
                return;

            auto* realm = realm_for_extension_code(document, extension, content_script.matcher.runs_in_main_world ? World::Main : World::Isolated);
            if (!realm)
                continue;
            for (auto const& file : content_script.js) {
                auto filename = MUST(String::formatted("chrome-extension://{}/{}", extension.id, file.path));
                run_script_in_realm(*realm, document.relevant_settings_object(), filename, file.source);
            }
        }
    }
}

void run_content_scripts(DOM::Document& document, RunAt run_at)
{
    if (!has_extensions() || !may_run_extensions_in(document))
        return;

    // Each point runs once, after the points before it, even if the document reached a later point without passing
    // through the hook of an earlier one.
    for (auto point : { RunAt::DocumentStart, RunAt::DocumentEnd, RunAt::DocumentIdle }) {
        if (to_underlying(point) > to_underlying(run_at))
            break;
        if (document.extension_content_scripts_have_run(point))
            continue;
        document.set_extension_content_scripts_have_run(point);

        // The CSS of the content scripts that match the document applies from the start, once it is known which do.
        if (point == RunAt::DocumentStart) {
            document.invalidate_extension_style_sheet();
            set_up_extension_page(document);
        }

        run_content_scripts_at(document, point);
    }
}

Utf16String style_sheet_for_document(DOM::Document const& document)
{
    if (!has_extensions() || document.is_decoded_svg())
        return {};

    Utf16StringBuilder builder;
    for (auto const& extension : extensions()) {
        for (auto const& content_script : extension.content_scripts) {
            if (content_script.css.is_empty() || !content_script_matches(document, extension, content_script))
                continue;
            if (!builder.is_empty())
                builder.append_ascii('\n');
            builder.append(content_script.css.utf16_view());
        }
    }
    for (auto const& css : document.injected_extension_css()) {
        if (!builder.is_empty())
            builder.append_ascii('\n');
        builder.append(css.utf16_view());
    }
    return builder.to_string();
}

// Waits for the value of injected code to settle, as chrome.scripting does for a promise, and reports its JSON.
static constexpr StringView report_result_source = R"~~~(
(value, report) => {
    Promise.resolve(value).then(
        (result) => report(JSON.stringify(result) ?? "null"),
        (error) => {
            reportError(error);
            report("null");
        });
}
)~~~"sv;

static JS::ThrowCompletionOr<JS::Value> evaluate_in_realm(JS::Realm& realm, HTML::EnvironmentSettingsObject& settings, String const& filename, Utf16String source)
{
    auto source_code = JS::SourceCode::create(Utf16String::from_utf8(filename), source);
    auto parsed = JS::ParsedProgram::parse(move(source), JS::ProgramType::Script, 1);
    auto script = JS::create_script(move(parsed), move(source_code), realm, filename, nullptr);
    if (script.is_error())
        return realm.vm().throw_completion<JS::SyntaxError>(script.error().first().to_utf16_string());

    HTML::prepare_to_run_script(settings);
    auto result = realm.vm().run(*script.value());
    HTML::clean_up_after_running_script(settings);
    return result;
}

struct InjectionResults : RefCounted<InjectionResults> {
    // NB: The results go to the UI process as JSON, and nothing that reports one holds a cell.
    GC_HOLDS_NO_CELL_EDGES;

    JsonArray results;
    size_t remaining { 0 };
    Function<void(String)> on_complete;

    void add(u64 frame_id, Optional<String> result_json)
    {
        JsonObject result;
        result.set("frameId"sv, frame_id);
        if (result_json.has_value()) {
            if (auto value = JsonParser::parse(*result_json); !value.is_error())
                result.set("result"sv, value.release_value());
        }
        results.must_append(move(result));
        did_finish_one();
    }

    // A document that is no longer the one the UI process checked is not injected into, and has no result.
    void skip() { did_finish_one(); }

    void did_finish_one()
    {
        if (--remaining == 0 && on_complete) {
            auto function = move(on_complete);
            function(results.serialized());
        }
    }
};

// Whether the document is still the active document of its frame, and fully active, as it was when the UI process
// checked it.
static bool is_still_the_checked_document(DOM::Document const& document)
{
    auto navigable = document.navigable();
    return navigable && navigable->active_document().ptr() == &document && document.is_fully_active();
}

static void inject_into_document(DOM::Document& document, u64 frame_id, Extension const& extension, JsonObject const& details, NonnullRefPtr<InjectionResults> results)
{
    auto kind = details.get_string("kind"sv).value_or({});

    if (!may_inject_into(document, extension)) {
        results->add(frame_id, {});
        return;
    }

    if (kind == "insert_css"sv || kind == "remove_css"sv) {
        auto css = Utf16String::from_utf8(details.get_string("css"sv).value_or({}));
        if (kind == "insert_css"sv)
            document.add_injected_extension_css(move(css));
        else
            document.remove_injected_extension_css(css);
        results->add(frame_id, {});
        return;
    }

    // NB: The result is reported from the isolated world even for code that runs in the page's.
    auto* isolated_world_pointer = realm_for_extension_code(document, extension, World::Isolated);
    auto* realm_pointer = realm_for_extension_code(document, extension, details.get_string("world"sv).value_or({}) == "MAIN"sv ? World::Main : World::Isolated);
    if (!isolated_world_pointer || !realm_pointer) {
        results->add(frame_id, {});
        return;
    }
    auto& isolated_world = *isolated_world_pointer;
    auto& realm = *realm_pointer;
    auto& settings = document.relevant_settings_object();

    JS::Value value = JS::js_undefined();
    if (auto sources = details.get_array("sources"sv); sources.has_value()) {
        for (auto const& source : sources->values()) {
            if (!source.is_object())
                continue;
            auto path = source.as_object().get_string("path"sv).value_or("_injected.js"_string);
            auto filename = MUST(String::formatted("chrome-extension://{}/{}", extension.id, path));
            auto result = evaluate_in_realm(realm, settings, filename, Utf16String::from_utf8(source.as_object().get_string("source"sv).value_or({})));
            if (result.is_error()) {
                HTML::report_an_exception(realm.global_object(), result.error_value());
                value = JS::js_undefined();
                break;
            }
            value = result.release_value();
        }
    }

    // The value is serialized in the isolated world, which the page cannot tamper with.
    auto& vm = isolated_world.vm();
    auto reporter = evaluate_in_realm(isolated_world, settings, MUST(String::formatted("chrome-extension://{}/_scripting.js", extension.id)), Utf16String::from_utf8(report_result_source));
    if (reporter.is_error() || !reporter.value().is_function()) {
        results->add(frame_id, {});
        return;
    }

    auto report = JS::NativeFunction::create(
        isolated_world,
        GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(vm.heap(), GC::captures(results, frame_id), [](auto& results, auto& frame_id, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            results->add(frame_id, TRY(vm.argument(0).to_utf16_string(vm)).to_well_formed_utf8());
            return JS::js_undefined();
        }),
        1, "report"_utf16_fly_string, &isolated_world);

    HTML::TemporaryExecutionContext execution_context { isolated_world, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes };
    if (auto result = JS::call(vm, reporter.value(), JS::js_undefined(), value, report); result.is_error()) {
        HTML::report_an_exception(isolated_world.global_object(), result.error_value());
        results->add(frame_id, {});
    }
}

void inject_into_frames(Page& page, String const& extension_id, String const& target_json, String const& details_json, Function<void(String)> on_complete)
{
    auto const* extension = extension_with_id(extension_id);
    auto target = JsonParser::parse(target_json);
    auto details = JsonParser::parse(details_json);
    if (!extension || target.is_error() || !target.value().is_object() || details.is_error() || !details.value().is_object()) {
        on_complete("[]"_string);
        return;
    }

    // The UI process names each frame with the document it checked the extension may access there. A frame that shows
    // another document by now, as one that navigated since, is left out: the extension may not access that one.
    Vector<DocumentTarget> targets;
    if (auto frames = target.value().as_object().get_array("frames"sv); frames.has_value()) {
        for (auto const& frame : frames->values()) {
            if (!frame.is_object())
                continue;
            auto frame_id = frame.as_object().get_integer<u64>("frameId"sv);
            auto document_id = frame.as_object().get_string("documentId"sv).map([](auto const& id) { return parse_document_id(id); }).value_or({});
            if (frame_id.has_value() && document_id.has_value())
                targets.append({ .frame_id = *frame_id, .document_id = *document_id });
        }
    }

    // NB: The results name each frame by the ID it had when the injection came, which the UI process sent.
    Vector<GC::Root<DOM::Document>> documents;
    Vector<u64> document_frame_ids;
    for (auto const& navigable : page.hosted_navigables()) {
        auto document = navigable->active_document();
        if (!document || !may_inject_into(*document, *extension))
            continue;
        auto frame_id = frame_id_of(*document);
        auto target_for_frame = targets.find_if([&](auto const& target) { return target.frame_id == frame_id; });
        if (target_for_frame == targets.end() || target_for_frame->document_id != document->id() || !is_still_the_checked_document(*document))
            continue;
        documents.append(GC::make_root(*document));
        document_frame_ids.append(frame_id);
    }

    if (documents.is_empty()) {
        on_complete("[]"_string);
        return;
    }

    auto results = make_ref_counted<InjectionResults>();
    results->remaining = documents.size();
    results->on_complete = move(on_complete);

    for (size_t i = 0; i < documents.size(); ++i) {
        auto& document = documents[i];
        auto frame_id = document_frame_ids[i];
        HTML::queue_global_task(HTML::Task::Source::DOMManipulation, HTML::relevant_realm(*document->window()).global_object(), GC::create_function<void()>(document->heap(), GC::captures(document, frame_id, results, extension_id, details_json), [](auto& document, auto& frame_id, auto& results, auto& extension_id, auto& details_json) {
            auto const* extension = extension_with_id(extension_id);
            auto details = JsonParser::parse(details_json);
            if (!extension || !document->window() || !is_still_the_checked_document(*document)) {
                results->skip();
                return;
            }
            inject_into_document(*document, frame_id, *extension, details.value().as_object(), results);
        }));
    }
}

}
