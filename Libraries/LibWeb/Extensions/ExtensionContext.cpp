/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibGC/Heap.h>
#include <LibGC/Root.h>
#include <LibGC/Weak.h>
#include <LibJS/Runtime/AbstractOperations.h>
#include <LibJS/Runtime/Error.h>
#include <LibJS/Runtime/FunctionObject.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Runtime/VM.h>
#include <LibJS/ScriptCompilation.h>
#include <LibJS/SourceCode.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/Extensions/ContentScripts.h>
#include <LibWeb/Extensions/ExtensionContext.h>
#include <LibWeb/HTML/EventLoop/EventLoop.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Scripting/ExceptionReporter.h>
#include <LibWeb/HTML/Scripting/Fetching.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/WebIDL/DOMException.h>
#include <LibWeb/WebIDL/ExceptionOrUtils.h>
#include <LibWeb/WebIDL/Promise.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>
#include <LibWebCommon/Extensions/FrameId.h>

namespace Web::Extensions {

GC_DEFINE_ALLOCATOR(ExtensionContext);

// The chrome object of a realm of an extension. The script evaluates to a function that takes the native function that
// calls an extension API, sets up the chrome object, and returns the function that dispatches an event to the realm.
//
// Every function of the APIs passes its arguments, as JSON, to the UI process, which carries the call out. Results and
// events come back as JSON too, as Chromium's runtime messaging serializes messages with JSON.
static constexpr StringView runtime_source = R"~~~(
(nativeCall, nativeMessages) => {
    "use strict";

    const extensionId = __EXTENSION_ID__;
    const manifest = __MANIFEST__;
    const contextType = __CONTEXT_TYPE__;

    const decode = (json) => (json === undefined || json === "" ? undefined : JSON.parse(json));

    let runtime;

    // The extension's messages, parsed when first asked for.
    let messages;
    const predefinedMessage = (name) => {
        const rtl = /^(ar|fa|he|ur|yi|ps|sd|ug|dv|ckb)(_|$)/.test(__UI_LOCALE__);
        switch (name) {
        case "@@extension_id": return extensionId;
        case "@@ui_locale": return __UI_LOCALE__;
        case "@@bidi_dir": return rtl ? "rtl" : "ltr";
        case "@@bidi_reversed_dir": return rtl ? "ltr" : "rtl";
        case "@@bidi_start_edge": return rtl ? "right" : "left";
        case "@@bidi_end_edge": return rtl ? "left" : "right";
        default: return "";
        }
    };

    // Calls an API, unless refusal says why the call fails without making it.
    function invoke(api, args, refusal) {
        let callback;
        if (args.length > 0 && typeof args[args.length - 1] === "function")
            callback = args.pop();
        while (args.length > 0 && args[args.length - 1] === undefined)
            args.pop();

        const promise = refusal ? Promise.reject(refusal) : nativeCall(api, JSON.stringify(args)).then(decode);
        if (!callback)
            return promise;

        promise.then(
            (result) => callback(result),
            (error) => {
                runtime.lastError = { message: error.message };
                try {
                    callback();
                } finally {
                    runtime.lastError = undefined;
                }
            });
        return undefined;
    }

    // A background page that may stop while idle tells the UI process which events it listens for, which start it
    // again. Like Chromium and Firefox, those are the ones it adds listeners for; a listener that it adds only later,
    // after an await, misses the event that started it again.
    // https://developer.chrome.com/docs/extensions/develop/concepts/service-workers/events
    const isBackgroundPage = __IS_BACKGROUND_PAGE__;
    const noteListening = (name, listening) => {
        if (isBackgroundPage && name !== undefined)
            nativeCall("_background.setListening", JSON.stringify([name, listening])).catch(() => {});
    };

    class ExtensionEvent {
        #listeners = [];
        #name;
        constructor(name) { this.#name = name; }
        addListener(listener) {
            if (this.#listeners.includes(listener))
                return;
            this.#listeners.push(listener);
            if (this.#listeners.length === 1)
                noteListening(this.#name, true);
        }
        removeListener(listener) {
            const index = this.#listeners.indexOf(listener);
            if (index === -1)
                return;
            this.#listeners.splice(index, 1);
            if (this.#listeners.length === 0)
                noteListening(this.#name, false);
        }
        hasListener(listener) { return this.#listeners.includes(listener); }
        hasListeners() { return this.#listeners.length > 0; }
        get listeners() { return [...this.#listeners]; }
    }

    const events = new Map();
    const event = (name) => {
        const extensionEvent = new ExtensionEvent(name);
        events.set(name, extensionEvent);
        return extensionEvent;
    };

    // https://developer.chrome.com/docs/extensions/develop/concepts/messaging#connect
    // A port is known by a random ID, which the UI process relays messages by between this context and the other end.
    const ports = new Map();
    const closePort = Symbol("closePort");

    class Port {
        #id;
        #disconnected = false;

        constructor(id, name, sender) {
            this.#id = id;
            this.name = name;
            if (sender !== undefined)
                this.sender = sender;
            this.onMessage = new ExtensionEvent();
            this.onDisconnect = new ExtensionEvent();
            ports.set(id, this);
        }

        postMessage(message) {
            if (this.#disconnected)
                throw new Error("Attempting to use a disconnected port object");
            nativeCall("runtime.port.postMessage", JSON.stringify([this.#id, message === undefined ? null : message])).catch(() => {});
        }

        disconnect() {
            if (this.#disconnected)
                return;
            this.#disconnected = true;
            ports.delete(this.#id);
            nativeCall("runtime.port.disconnect", JSON.stringify([this.#id])).catch(() => {});
        }

        // The other end went, or never was, which errorMessage tells of.
        [closePort](errorMessage) {
            if (this.#disconnected)
                return;
            this.#disconnected = true;
            ports.delete(this.#id);
            if (errorMessage)
                runtime.lastError = { message: errorMessage };
            try {
                for (const listener of this.onDisconnect.listeners) {
                    try {
                        listener(this);
                    } catch (error) {
                        reportError(error);
                    }
                }
            } finally {
                runtime.lastError = undefined;
            }
        }
    }

    // Opens a port with api, unless refusal says why it can't be, which the port's onDisconnect then tells of.
    function openPort(api, name, args, refusal) {
        const bytes = new Uint8Array(16);
        crypto.getRandomValues(bytes);
        const id = Array.from(bytes, (byte) => byte.toString(16).padStart(2, "0")).join("");
        const port = new Port(id, name === undefined ? "" : String(name));
        if (refusal)
            setTimeout(() => port[closePort](refusal));
        else
            nativeCall(api, JSON.stringify([id, port.name, ...args])).catch((error) => port[closePort](error.message));
        return port;
    }

    let nextMenuItemId = 1;

    const namespace = (name, functions = [], eventNames = [], extra = {}) => {
        const object = { ...extra };
        for (const functionName of functions)
            object[functionName] = (...args) => invoke(`${name}.${functionName}`, args);
        for (const eventName of eventNames)
            object[eventName] = event(`${name}.${eventName}`);
        return object;
    };

    const storageArea = (area) => namespace(`storage.${area}`,
        ["get", "set", "remove", "clear", "getBytesInUse", "setAccessLevel", "getKeys"], ["onChanged"]);

    // Content scripts may use runtime only to message the extension, as in Chromium.
    runtime = namespace("runtime",
        contextType === "extension_page"
            ? ["getPlatformInfo", "openOptionsPage", "reload", "requestUpdateCheck", "setUninstallURL", "getContexts"]
            : [],
        ["onMessage", "onConnect", "onInstalled", "onStartup", "onSuspend", "onSuspendCanceled", "onUpdateAvailable", "onMessageExternal"],
        {
            id: extensionId,
            lastError: undefined,
            getManifest: () => structuredClone(manifest),
            getURL: (path) => `chrome-extension://${extensionId}/${String(path).replace(/^\/+/, "")}`,
            sendMessage(...args) {
                // The ID of another extension may come first.
                if (args.length >= 2 && (typeof args[0] === "string" || args[0] === null) && typeof args[1] !== "function")
                    args.shift();
                return invoke("runtime.sendMessage", args);
            },
            connect(...args) {
                // The ID of another extension may come first.
                let otherExtensionId;
                if (typeof args[0] === "string" || args[0] === null || (args[0] === undefined && args.length > 1))
                    otherExtensionId = args.shift();
                const connectInfo = args[0] ?? {};
                const refusal = otherExtensionId && otherExtensionId !== extensionId
                    ? "Connecting to another extension is not supported"
                    : undefined;
                return openPort("runtime.connect", connectInfo.name, [], refusal);
            },
        });

    const chrome = {
        runtime,
        storage: {
            local: storageArea("local"),
            sync: storageArea("sync"),
            session: storageArea("session"),
            managed: storageArea("managed"),
            onChanged: event("storage.onChanged"),
        },
        i18n: {
            // https://developer.chrome.com/docs/extensions/reference/api/i18n#method-getMessage
            getMessage(messageName, substitutions) {
                const name = String(messageName).toLowerCase();
                if (name.startsWith("@@"))
                    return predefinedMessage(name);
                messages ??= JSON.parse(nativeMessages());
                const message = messages[name];
                if (!message || typeof message.message !== "string")
                    return "";
                if (substitutions === undefined || substitutions === null)
                    substitutions = [];
                else if (!Array.isArray(substitutions))
                    substitutions = [substitutions];
                substitutions = substitutions.slice(0, 9).map(String);

                const putInSubstitutions = (text) => text.replace(/\$(\$|[1-9])/g,
                    (_, which) => (which === "$" ? "$" : substitutions[Number(which) - 1] ?? ""));
                const placeholders = Object.fromEntries(Object.entries(message.placeholders ?? {})
                    .map(([key, value]) => [key.toLowerCase(), value?.content ?? ""]));
                return message.message.replace(/\$([A-Za-z0-9_@]+)\$|\$(\$|[1-9])/g, (whole, placeholder, which) => {
                    if (placeholder !== undefined)
                        return placeholder.toLowerCase() in placeholders ? putInSubstitutions(String(placeholders[placeholder.toLowerCase()])) : whole;
                    return which === "$" ? "$" : substitutions[Number(which) - 1] ?? "";
                });
            },
            getUILanguage: () => navigator.language,
            getAcceptLanguages: (callback) => {
                const languages = [...navigator.languages];
                return callback ? callback(languages) : Promise.resolve(languages);
            },
        },
        extension: {
            inIncognitoContext: false,
            getURL: (path) => runtime.getURL(path),
        },
    };

    if (contextType === "extension_page") {
        Object.assign(chrome, {
            tabs: namespace("tabs",
                ["query", "get", "getCurrent", "create", "update", "remove", "reload", "duplicate", "move", "sendMessage",
                    "getZoom", "setZoom", "goBack", "goForward", "discard", "highlight", "captureVisibleTab", "detectLanguage"],
                ["onActivated", "onCreated", "onRemoved", "onUpdated", "onReplaced", "onMoved", "onAttached",
                    "onDetached", "onHighlighted", "onZoomChange"],
                {
                    TAB_ID_NONE: -1,
                    connect(tabId, connectInfo = {}) {
                        return openPort("tabs.connect", connectInfo.name, [tabId, connectInfo.frameId ?? null]);
                    },
                }),
            windows: namespace("windows",
                ["get", "getAll", "getCurrent", "getLastFocused", "create", "update", "remove"],
                ["onCreated", "onRemoved", "onFocusChanged", "onBoundsChanged"],
                { WINDOW_ID_NONE: -1, WINDOW_ID_CURRENT: -2 }),
            webNavigation: namespace("webNavigation",
                ["getFrame", "getAllFrames"],
                ["onBeforeNavigate", "onCommitted", "onDOMContentLoaded", "onCompleted", "onErrorOccurred",
                    "onCreatedNavigationTarget", "onReferenceFragmentUpdated", "onTabReplaced", "onHistoryStateUpdated"]),
            scripting: namespace("scripting", ["insertCSS", "removeCSS", "registerContentScripts",
                "unregisterContentScripts", "getRegisteredContentScripts", "updateContentScripts"], [], {
                ExecutionWorld: { ISOLATED: "ISOLATED", MAIN: "MAIN" },
                StyleOrigin: { AUTHOR: "AUTHOR", USER: "USER" },
                // A function cannot be sent as JSON, so its source is sent, to run where it is injected.
                executeScript(injection, callback) {
                    const details = { ...injection };
                    const func = details.func ?? details.function;
                    delete details.function;
                    if (typeof func === "function")
                        details.func = String(func);
                    return invoke("scripting.executeScript", callback ? [details, callback] : [details]);
                },
            }),
            history: namespace("history", ["search", "getVisits", "addUrl", "deleteUrl", "deleteRange", "deleteAll"],
                ["onVisited", "onVisitRemoved"]),
            bookmarks: namespace("bookmarks", ["get", "getChildren", "getRecent", "getTree", "getSubTree", "search",
                "create", "move", "update", "remove", "removeTree"], ["onCreated", "onRemoved", "onChanged", "onMoved",
                "onChildrenReordered", "onImportBegan", "onImportEnded"]),
            sessions: namespace("sessions", ["getRecentlyClosed", "getDevices", "restore"], ["onChanged"],
                { MAX_SESSION_RESULTS: 25 }),
            search: namespace("search", ["query"]),
            notifications: namespace("notifications", ["create", "update", "clear", "getAll", "getPermissionLevel"],
                ["onClosed", "onClicked", "onButtonClicked", "onPermissionLevelChanged", "onShowSettings"]),
            action: namespace("action", ["setIcon", "setTitle", "getTitle", "setBadgeText", "getBadgeText",
                "setBadgeBackgroundColor", "getBadgeBackgroundColor", "setBadgeTextColor", "getBadgeTextColor",
                "setPopup", "getPopup", "enable", "disable", "isEnabled", "getUserSettings", "openPopup"], ["onClicked"]),
            commands: namespace("commands", ["getAll"], ["onCommand"]),
            permissions: namespace("permissions", ["contains", "getAll", "remove"], ["onAdded", "onRemoved"], {
                // Like Chromium, which asks the user only when they did something that led to the request.
                // https://developer.chrome.com/docs/extensions/reference/api/permissions#method-request
                request(...args) {
                    const refusal = navigator.userActivation.isActive
                        ? undefined : new Error("This function must be called during a user gesture");
                    return invoke("permissions.request", args, refusal);
                },
            }),
            contextMenus: namespace("contextMenus", ["update", "remove", "removeAll"], ["onClicked"], {
                ACTION_MENU_TOP_LEVEL_LIMIT: 6,
                ContextType: Object.fromEntries(["all", "page", "frame", "selection", "link", "editable", "image",
                    "video", "audio", "launcher", "browser_action", "page_action", "action"]
                    .map(type => [type.toUpperCase(), type])),
                ItemType: { NORMAL: "normal", CHECKBOX: "checkbox", RADIO: "radio", SEPARATOR: "separator" },
                // The ID of the item comes back at once, so that items may go under it before it is made.
                // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-create
                create(createProperties, callback) {
                    const properties = { ...createProperties };
                    // FIXME: Number the items of every context of an extension as one, rather than each context its own.
                    if (properties.id === undefined || properties.id === null)
                        properties.id = nextMenuItemId++;
                    const onclick = properties.onclick;
                    delete properties.onclick;
                    if (typeof onclick === "function") {
                        chrome.contextMenus.onClicked.addListener((info, tab) => {
                            if (info.menuItemId === properties.id)
                                onclick(info, tab);
                        });
                    }
                    if (typeof callback === "function")
                        invoke("contextMenus.create", [properties, callback]);
                    else
                        invoke("contextMenus.create", [properties]).catch(error => console.error(`Unchecked runtime.lastError: ${error.message}`));
                    return properties.id;
                },
            }),
            alarms: namespace("alarms", ["create", "get", "getAll", "clear", "clearAll"], ["onAlarm"]),
            offscreen: namespace("offscreen", ["createDocument", "closeDocument", "hasDocument"]),
            idle: namespace("idle", ["queryState", "setDetectionInterval", "getAutoLockDelay"], ["onStateChanged"],
                { IdleState: { ACTIVE: "active", IDLE: "idle", LOCKED: "locked" } }),
            // Without the "management" permission, an extension may only learn of itself.
            management: namespace("management", ["getSelf"]),
            // FIXME: The events of webRequest never fire yet: the requests that frames and workers make don't pass
            //        through the UI process. Extensions that observe requests, such as Bitwarden for the
            //        Permissions-Policy headers of the pages it fills passkeys in, find no requests to observe.
            webRequest: namespace("webRequest", ["handlerBehaviorChanged"], ["onBeforeRequest", "onBeforeSendHeaders",
                "onSendHeaders", "onHeadersReceived", "onAuthRequired", "onResponseStarted", "onBeforeRedirect",
                "onCompleted", "onErrorOccurred", "onActionIgnored"], { MAX_HANDLER_BEHAVIOR_CHANGED_CALLS_PER_10_MINUTES: 20 }),
        });
        // ImageData keeps its size in getters, which JSON leaves out, so setIcon passes its pixels as a plain object.
        const plainImageData = (imageData) => ({ width: imageData.width, height: imageData.height,
            data: Array.from(imageData.data) });
        const setIcon = chrome.action.setIcon;
        chrome.action.setIcon = (details, ...rest) => {
            const imageData = details?.imageData;
            if (imageData && typeof imageData === "object") {
                let converted;
                if ("width" in imageData && "data" in imageData) {
                    converted = plainImageData(imageData);
                } else {
                    converted = {};
                    for (const [size, image] of Object.entries(imageData))
                        converted[size] = plainImageData(image);
                }
                details = { ...details, imageData: converted };
            }
            return setIcon(details, ...rest);
        };
        chrome.browserAction = chrome.action;

        // A popup takes the size of its page, as Chromium sizes one, so a page tells its size to the UI process,
        // which passes it on only for a popup.
        if (typeof window !== "undefined" && window.top === window) {
            const reportSize = () => {
                const root = document.documentElement;
                if (!root)
                    return;
                const previousWidth = root.style.width;
                root.style.width = "max-content";
                const width = Math.ceil(root.getBoundingClientRect().width);
                root.style.width = previousWidth;
                // NB: The root's scrollHeight is never less than the viewport's, which would keep a popup from
                //     shrinking.
                const height = Math.ceil(Math.max(root.getBoundingClientRect().height,
                    document.body ? document.body.scrollHeight : 0));
                nativeCall("_popup.setSize", JSON.stringify([width, height])).catch(() => {});
            };
            window.addEventListener("load", () => {
                reportSize();
                new ResizeObserver(reportSize).observe(document.body ?? document.documentElement);
            });
        }
    }

    // https://developer.chrome.com/docs/extensions/reference/permissions-list
    // The namespaces that need a permission are there only with it, or if the manifest lists it among the optional
    // permissions, which the user may grant later. Until then, the UI process refuses their calls.
    const permissions = [manifest.permissions, manifest.optional_permissions].flatMap(list => Array.isArray(list) ? list : []);
    for (const name of ["storage", "webNavigation", "scripting", "history", "bookmarks", "sessions", "search",
        "notifications", "contextMenus", "alarms", "offscreen", "idle", "webRequest"]) {
        if (!permissions.includes(name))
            delete chrome[name];
    }

    globalThis.chrome = chrome;

    // Runs the listeners of event with the arguments that arguments_json holds, and calls respond with the JSON of a
    // response one of them gave, or with nothing if none did.
    return (name, argumentsJSON, respond) => {
        const extensionEvent = events.get(name);
        const args = decode(argumentsJSON) ?? [];
        const listeners = extensionEvent ? extensionEvent.listeners : [];

        // A port opened elsewhere is connected to this context if it listens for one. The UI process learns of that
        // from the response.
        if (name === "runtime.onConnect") {
            const [id, portName, sender] = args;
            if (listeners.length === 0 || ports.has(id)) {
                respond();
                return;
            }
            const port = new Port(id, portName, sender);
            for (const listener of listeners) {
                try {
                    listener(port);
                } catch (error) {
                    reportError(error);
                }
            }
            respond(JSON.stringify(true));
            return;
        }
        if (name === "runtime.port.onMessage") {
            const [id, message] = args;
            const port = ports.get(id);
            for (const listener of port ? port.onMessage.listeners : []) {
                try {
                    listener(message, port);
                } catch (error) {
                    reportError(error);
                }
            }
            respond();
            return;
        }
        if (name === "runtime.port.onDisconnect") {
            const [id, errorMessage] = args;
            ports.get(id)?.[closePort](errorMessage ?? undefined);
            respond();
            return;
        }

        if (name !== "runtime.onMessage") {
            // Like Firefox, the background page stops only once the promises that listeners of runtime.onSuspend
            // return have settled (the UI process waits a few seconds at most).
            const pending = [];
            for (const listener of listeners) {
                try {
                    const result = listener(...args);
                    if (name === "runtime.onSuspend" && typeof result?.then === "function")
                        pending.push(result);
                } catch (error) {
                    reportError(error);
                }
            }
            if (pending.length === 0) {
                respond();
                return;
            }
            Promise.allSettled(pending).then(() => respond());
            return;
        }

        // https://developer.chrome.com/docs/extensions/develop/concepts/messaging
        // A listener responds by calling sendResponse, or later if it returns true. Like Firefox, a promise that a
        // listener returns responds with its value too.
        let responded = false;
        let respondsLater = false;
        const sendResponse = (response) => {
            if (responded)
                return;
            responded = true;
            respond(JSON.stringify(response ?? null));
        };

        const [message, sender] = args;
        for (const listener of listeners) {
            let result;
            try {
                result = listener(message, sender, sendResponse);
            } catch (error) {
                reportError(error);
                continue;
            }
            if (result === true) {
                respondsLater = true;
            } else if (result && typeof result.then === "function") {
                respondsLater = true;
                result.then(sendResponse, (error) => {
                    reportError(error);
                    sendResponse(undefined);
                });
            }
        }

        // A context that listened but didn't respond tells so with an empty response, which any other context's
        // response wins over. Without a listener anywhere, the sender learns that no one received the message.
        if (!respondsLater && !responded) {
            responded = true;
            respond(listeners.length > 0 ? "" : undefined);
        }
    };
}
)~~~"sv;

static Utf16String runtime_source_for(Extension const& extension, ExtensionContext::Type type, bool is_background_page)
{
    ByteString source = runtime_source;
    source = source.replace("__IS_BACKGROUND_PAGE__"sv, is_background_page ? "true"sv : "false"sv, ReplaceMode::FirstOnly);
    source = source.replace("__EXTENSION_ID__"sv, JsonValue { extension.id }.serialized(), ReplaceMode::FirstOnly);
    source = source.replace("__MANIFEST__"sv, extension.manifest_json, ReplaceMode::FirstOnly);
    source = source.replace("__UI_LOCALE__"sv, JsonValue { extension.ui_locale }.serialized(), ReplaceMode::All);
    source = source.replace("__CONTEXT_TYPE__"sv, type == ExtensionContext::Type::ContentScript ? "\"content_script\""sv : "\"extension_page\""sv, ReplaceMode::FirstOnly);
    return Utf16String::from_utf8(source.view());
}

struct SharedResponder : RefCounted<SharedResponder> {
    // NB: The responses go to the UI process, and nothing that responds holds a cell.
    GC_HOLDS_NO_CELL_EDGES;

    explicit SharedResponder(Function<void(Optional<String>)> function)
        : function(move(function))
    {
    }

    Function<void(Optional<String>)> function;
};

struct PendingCall {
    GC::Root<WebIDL::Promise> promise;
    GC::Root<JS::Realm> realm;
};

static HashMap<u64, PendingCall>& pending_calls()
{
    static auto& calls = *new HashMap<u64, PendingCall>;
    return calls;
}

u64 frame_id_of(DOM::Document const& document)
{
    auto navigable = document.navigable();
    if (!navigable)
        return 0;
    return frame_id_for_navigable(navigable->id(), navigable->is_top_level_traversable());
}

static String context_json_for(DOM::Document const& document, ExtensionContext::Type type)
{
    JsonObject context;
    context.set("contextType"sv, type == ExtensionContext::Type::ContentScript ? "content_script"sv : "extension_page"sv);
    context.set("frameId"sv, frame_id_of(document));
    // NB: The UI process knows the document by the same ID, which tells it from the others its frame shows.
    context.set("documentId"sv, serialize_document_id(document.id()));
    context.set("url"sv, document.url().serialize());
    if (auto navigable = document.navigable(); navigable && navigable->parent())
        context.set("parentFrameId"sv, frame_id_for_navigable(navigable->parent()->id(), navigable->parent()->is_top_level_traversable()));
    return context.serialized();
}

static u64 send_api_call(DOM::Document& document, JS::Realm& realm, WebIDL::Promise& promise, String const& extension_id, String const& context_json, String const& api, String const& arguments_json)
{
    static u64 s_next_call_id = 0;
    auto call_id = ++s_next_call_id;
    pending_calls().set(call_id, { GC::make_root(promise), GC::make_root(realm) });
    document.page().client().page_did_call_extension_api(extension_id, context_json, api, arguments_json, call_id);
    return call_id;
}

// Whether document is the page that runs an extension's Manifest V3 service worker, as a classic script.
static bool is_classic_service_worker_page(DOM::Document const& document, Extension const& extension)
{
    auto background = extension.manifest.get_object("background"sv);
    if (!background.has_value() || !background->has_string("service_worker"sv))
        return false;
    if (background->get_string("type"sv).value_or({}) == "module"sv)
        return false;
    return document.url().serialize_path() == "/_generated_background_page.html"sv;
}

// Whether document is the extension's background page (or the page that runs its service worker). A tab may show the
// same page, so the UI process checks the view too.
static bool is_background_page(DOM::Document const& document, Extension const& extension)
{
    auto navigable = document.navigable();
    if (!navigable || !navigable->is_top_level_traversable())
        return false;
    auto path = document.url().serialize_path();
    if (path == "/_generated_background_page.html"sv)
        return true;
    auto background = extension.manifest.get_object("background"sv);
    if (!background.has_value())
        return false;
    auto page = background->get_string("page"sv);
    return page.has_value() && path.trim("/"sv, TrimMode::Left) == page->bytes_as_string_view().trim("/"sv, TrimMode::Left);
}

// https://html.spec.whatwg.org/multipage/workers.html#importing-scripts-and-libraries
// A service worker loads more scripts with importScripts(), which bundlers use to load the chunks of the code. The page
// that runs the service worker has it too, taking only the extension's own scripts, as its Content Security Policy
// ("script-src 'self'") would.
static void install_import_scripts(JS::Realm& realm, String const& extension_id)
{
    auto& vm = realm.vm();
    auto import_scripts = JS::NativeFunction::create(
        realm,
        GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(vm.heap(), GC::captures(extension_id), [](auto& extension_id, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            auto& settings_object = HTML::current_settings_object();

            Vector<URL::URL> url_records;
            for (size_t i = 0; i < vm.argument_count(); ++i) {
                auto url = TRY(vm.argument(i).to_utf16_string(vm));
                auto url_record = settings_object.encoding_parse_url(url);
                auto& realm = *vm.current_realm();
                if (!url_record.has_value())
                    return Web::throw_completion(realm, WebIDL::SyntaxError::create("Invalid URL"_utf16));
                // NB: Like a script the policy refuses, which fails to load, as in Chromium.
                if (url_record->scheme() != "chrome-extension"sv || url_record->serialized_host() != extension_id)
                    return Web::throw_completion(realm, WebIDL::NetworkError::create("importScripts() may only load the extension's own scripts"_utf16));
                url_records.append(url_record.release_value());
            }

            for (auto const& url_record : url_records) {
                auto classic_script = TRY(WebIDL::throw_dom_exception_if_needed(vm, *vm.current_realm(), [&] {
                    return HTML::fetch_a_classic_worker_imported_script(url_record, settings_object);
                }));
                // Rethrows what the script threw, as importScripts() does.
                auto completion = classic_script->run(HTML::ClassicScript::RethrowErrors::Yes);
                if (completion.is_error())
                    return completion.release_error();
            }
            return JS::js_undefined();
        }),
        0, "importScripts"_utf16_fly_string, &realm);
    MUST(realm.global_object().create_data_property_or_throw("importScripts"_utf16_fly_string, import_scripts));
}

GC::Ref<ExtensionContext> ExtensionContext::create(DOM::Document& document, JS::Realm& realm, Extension const& extension, Type type)
{
    // NB: realm_for_extension_code() refuses documents restricted for injection before a content script's world is made.
    VERIFY(type != Type::ContentScript || !is_restricted_for_injection(injection_target_for(document), extension.id));

    auto& vm = realm.vm();
    auto context = vm.heap().allocate<ExtensionContext>(extension.id, type, realm);

    auto& settings = document.relevant_settings_object();
    auto source = runtime_source_for(extension, type, type == Type::ExtensionPage && is_background_page(document, extension));
    auto filename = MUST(String::formatted("chrome-extension://{}/_runtime.js", extension.id));
    auto source_code = JS::SourceCode::create(Utf16String::from_utf8(filename), source);
    auto parsed = JS::ParsedProgram::parse(move(source), JS::ProgramType::Script, 1);
    auto script = JS::create_script(move(parsed), move(source_code), realm, filename, nullptr);
    VERIFY(!script.is_error());

    // The native function sends a call to the UI process, and returns a promise that its result settles.
    auto native_call = JS::NativeFunction::create(
        realm,
        GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(vm.heap(), GC::captures(GC::Weak<DOM::Document> { document }, extension.id, type), [](auto& weak_document, auto& extension_id, auto& type, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            auto api = TRY(vm.argument(0).to_utf16_string(vm)).to_well_formed_utf8();
            auto arguments_json = TRY(vm.argument(1).to_utf16_string(vm)).to_well_formed_utf8();
            auto& realm = *vm.current_realm();
            auto promise = WebIDL::create_promise(realm);

            auto document = weak_document.ptr();
            if (!document || !document->navigable()) {
                WebIDL::reject_promise(realm, promise, JS::Error::create(realm, "The document of this context has gone away"_utf16));
                return promise->promise();
            }

            // NB: A call that needs a user gesture uses up the window's activation here, as the UI process uses up the
            //     gesture it decides by, so that the two agree, and one click asks once.
            if (api == "permissions.request"sv) {
                if (auto window = document->window(); window && window->has_transient_activation())
                    window->consume_user_activation();
            }

            send_api_call(*document, realm, promise, extension_id, context_json_for(*document, type), api, arguments_json);
            return promise->promise();
        }),
        2, "call"_utf16_fly_string, &realm);

    if (type == Type::ExtensionPage && is_classic_service_worker_page(document, extension))
        install_import_scripts(realm, extension.id);

    HTML::prepare_to_run_script(settings);
    auto result = vm.run(*script.value());
    if (!result.is_error() && result.value().is_function()) {
        // The messages are kept as JSON until the extension first asks for one, as most contexts never do.
        auto native_messages = JS::NativeFunction::create(
            realm,
            GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(vm.heap(), GC::captures(extension.messages_json), [](auto& messages_json, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
                return JS::PrimitiveString::create(vm, Utf16String::from_utf8(messages_json.is_empty() ? "{}"sv : messages_json.bytes_as_string_view()));
            }),
            0, "messages"_utf16_fly_string, &realm);
        auto dispatcher = JS::call(vm, result.value(), JS::js_undefined(), native_call, native_messages);
        if (dispatcher.is_error())
            HTML::report_an_exception(realm.global_object(), dispatcher.error_value());
        else if (auto dispatcher_value = dispatcher.release_value(); dispatcher_value.is_function())
            context->m_dispatcher = &dispatcher_value.as_function();
    } else if (result.is_error()) {
        HTML::report_an_exception(realm.global_object(), result.error_value());
    }
    HTML::clean_up_after_running_script(settings);

    return context;
}

ExtensionContext::ExtensionContext(String extension_id, Type type, JS::Realm& realm)
    : m_extension_id(move(extension_id))
    , m_type(type)
    , m_realm(realm)
{
}

void ExtensionContext::visit_edges(Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_realm);
    visitor.visit(m_dispatcher);
}

void ExtensionContext::dispatch_event(String const& event, String const& arguments_json, Function<void(Optional<String>)> on_complete)
{
    if (!m_dispatcher) {
        on_complete({});
        return;
    }

    auto& realm = *m_realm;
    auto& vm = realm.vm();

    // The listeners may respond once, at once or later.
    auto shared_on_complete = make_ref_counted<SharedResponder>(move(on_complete));
    auto respond = JS::NativeFunction::create(
        realm,
        GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(vm.heap(), GC::captures(shared_on_complete), [](auto& shared_on_complete, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            if (!shared_on_complete->function)
                return JS::js_undefined();
            Optional<String> response;
            if (!vm.argument(0).is_undefined())
                response = TRY(vm.argument(0).to_utf16_string(vm)).to_well_formed_utf8();
            auto function = move(shared_on_complete->function);
            function(move(response));
            return JS::js_undefined();
        }),
        1, "respond"_utf16_fly_string, &realm);

    HTML::TemporaryExecutionContext execution_context { realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes };
    auto result = JS::call(vm, *m_dispatcher, JS::js_undefined(), JS::PrimitiveString::create(vm, Utf16String::from_utf8(event)), JS::PrimitiveString::create(vm, Utf16String::from_utf8(arguments_json)), respond);
    if (result.is_error()) {
        HTML::report_an_exception(realm.global_object(), result.error_value());
        if (shared_on_complete->function) {
            auto function = move(shared_on_complete->function);
            function({});
        }
    }
}

GC::Ref<WebIDL::Promise> call_api_for_testing(DOM::Document& document, JS::Realm& realm, JsonObject const& fields)
{
    auto promise = WebIDL::create_promise(realm);
    if (!document.navigable()) {
        WebIDL::reject_promise(realm, promise, JS::Error::create(realm, "The document has no navigable"_utf16));
        return promise;
    }

    auto context = MUST(JsonParser::parse(context_json_for(document, ExtensionContext::Type::ContentScript))).as_object();
    if (auto overrides = fields.get_object("context"sv); overrides.has_value()) {
        overrides->for_each_member([&](auto const& name, auto const& value) {
            if (value.is_null())
                context.remove(name);
            else
                context.set(name, value);
        });
    }

    send_api_call(document, realm, promise,
        fields.get_string("extension_id"sv).value_or({}),
        context.serialized(),
        fields.get_string("api"sv).value_or({}),
        fields.get_string("arguments"sv).value_or("[]"_string));
    return promise;
}

static JsonArray& received_extension_ipc()
{
    static auto& received = *new JsonArray;
    return received;
}

void record_received_extension_ipc_for_testing(JsonObject message)
{
    received_extension_ipc().must_append(move(message));
}

String received_extension_ipc_for_testing()
{
    return received_extension_ipc().serialized();
}

void complete_api_call(u64 call_id, bool is_error, String const& payload)
{
    auto call = pending_calls().take(call_id);
    if (!call.has_value())
        return;

    auto& realm = *call->realm;
    HTML::queue_global_task(HTML::Task::Source::DOMManipulation, realm.global_object(), GC::create_function<void()>(realm.heap(), GC::captures(call->realm, call->promise, is_error, payload), [](auto& realm, auto& promise, auto& is_error, auto& payload) {
        // A content script's world goes away with its document. The window may outlive it, as an initial about:blank
        // document's window does for the document that replaces it, so the task runs, but nothing may run in the world.
        if (Bindings::host_defined_wrapper_world(*realm).is_detached())
            return;
        HTML::TemporaryExecutionContext execution_context { *realm, HTML::TemporaryExecutionContext::CallbacksEnabled::Yes };
        if (is_error)
            WebIDL::reject_promise(*realm, *promise, JS::Error::create(*realm, Utf16String::from_utf8(payload)));
        else
            WebIDL::resolve_promise(*realm, *promise, JS::PrimitiveString::create(realm->vm(), Utf16String::from_utf8(payload)));
    }));
}

// The UI process names the contexts an event is for, as {"frames": [{"frameId", "documentId", "contextType"}]}: each a
// frame's document and what it is to the extension, as the UI process knows them. A context whose document the frame
// no longer shows is passed over.
void dispatch_event(Page& page, String const& extension_id, String const& target_json, String const& event, String const& arguments_json, Function<void(Optional<String>)> on_complete)
{
    struct Wanted {
        u64 frame_id { 0 };
        String document_id;
        ExtensionContext::Type type;
    };
    Vector<Wanted> wanted;
    if (auto target = JsonParser::parse(target_json); !target.is_error() && target.value().is_object()) {
        if (auto frames = target.value().as_object().get_array("frames"sv); frames.has_value()) {
            frames->for_each([&](JsonValue const& frame) {
                if (!frame.is_object())
                    return;
                auto frame_id = frame.as_object().get_integer<u64>("frameId"sv);
                auto document_id = frame.as_object().get_string("documentId"sv);
                auto type = frame.as_object().get_string("contextType"sv);
                if (!frame_id.has_value() || !document_id.has_value() || !type.has_value())
                    return;
                wanted.append({ *frame_id, *document_id, *type == "content_script"sv ? ExtensionContext::Type::ContentScript : ExtensionContext::Type::ExtensionPage });
            });
        }
    }

    Vector<GC::Root<ExtensionContext>> contexts;
    Vector<u64> frame_ids;
    for (auto const& navigable : page.hosted_navigables()) {
        auto document = navigable->active_document();
        if (!document)
            continue;
        auto context = document->extension_context(extension_id);
        if (!context)
            continue;
        auto document_frame_id = frame_id_of(*document);
        auto document_id = serialize_document_id(document->id());
        auto is_wanted = any_of(wanted, [&](auto const& entry) {
            return entry.frame_id == document_frame_id && entry.document_id == document_id && entry.type == context->type();
        });
        if (!is_wanted)
            continue;
        contexts.append(GC::make_root(*context));
        frame_ids.append(document_frame_id);
    }

    if (contexts.is_empty()) {
        on_complete({});
        return;
    }

    // The first response wins. An empty response, from a context that listened but didn't respond, gives way to any
    // other. Without a response, the dispatch completes once every context has run its listeners.
    //
    // A port may connect to several frames, so for runtime.onConnect the response is the JSON array of the IDs of the
    // frames that took the port.
    struct State : RefCounted<State> {
        GC_HOLDS_NO_CELL_EDGES;
        size_t remaining { 0 };
        bool collects_frames { false };
        Optional<String> weak_response;
        JsonArray frames;
        Function<void(Optional<String>)> on_complete;
    };
    auto state = make_ref_counted<State>();
    state->remaining = contexts.size();
    state->collects_frames = event == "runtime.onConnect"sv;
    state->on_complete = move(on_complete);

    for (size_t i = 0; i < contexts.size(); ++i) {
        auto& context = contexts[i];
        auto context_frame_id = frame_ids[i];
        HTML::queue_global_task(HTML::Task::Source::DOMManipulation, context->realm().global_object(), GC::create_function<void()>(context->heap(), GC::captures(context, state, event, arguments_json, context_frame_id), [](auto& context, auto& state, auto& event, auto& arguments_json, auto& context_frame_id) {
            context->dispatch_event(event, arguments_json, [state, context_frame_id](Optional<String> response) {
                --state->remaining;
                if (!state->on_complete)
                    return;
                if (state->collects_frames) {
                    if (response.has_value())
                        state->frames.must_append(context_frame_id);
                    if (state->remaining == 0) {
                        auto on_complete = move(state->on_complete);
                        on_complete(state->frames.is_empty() ? Optional<String> {} : Optional<String> { state->frames.serialized() });
                    }
                    return;
                }
                if (response.has_value() && !response->is_empty()) {
                    auto on_complete = move(state->on_complete);
                    on_complete(move(response));
                    return;
                }
                if (response.has_value())
                    state->weak_response = move(response);
                if (state->remaining == 0) {
                    auto on_complete = move(state->on_complete);
                    on_complete(move(state->weak_response));
                }
            });
        }));
    }
}

}
