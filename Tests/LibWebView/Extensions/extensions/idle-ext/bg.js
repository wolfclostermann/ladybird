// Each start of the background, and what it was told, goes into a log in local storage. The number of starts is kept in
// session storage, which outlives the background but not the browser.

const log = entry =>
    chrome.storage.local.get({ log: [] }).then(({ log }) => chrome.storage.local.set({ log: [...log, entry] }));

const started = chrome.storage.session.get({ starts: 0 }).then(({ starts }) => {
    starts += 1;
    return chrome.storage.session
        .set({ starts })
        .then(() => log(`start ${starts}`))
        .then(() => starts);
});

chrome.runtime.onInstalled.addListener(({ reason }) => started.then(() => log(`installed ${reason}`)));
chrome.runtime.onStartup.addListener(() => started.then(() => log("startup")));
// How long the listener of runtime.onSuspend holds the background before it may stop: not at all, a number of
// milliseconds, or "never". The tests set it, and it lasts as long as this start of the background.
let suspendHold;
chrome.runtime.onSuspend.addListener(() =>
    started.then(async starts => {
        await log(`suspend ${starts}`);
        if (suspendHold === "never") return new Promise(() => {});
        if (suspendHold !== undefined) await new Promise(resolve => setTimeout(resolve, suspendHold));
    })
);
chrome.runtime.onSuspendCanceled.addListener(() => started.then(starts => log(`suspend canceled ${starts}`)));

// Calls an extension API every half second for a while, which keeps the background running.
const pollApi = milliseconds => {
    const until = Date.now() + milliseconds;
    const timer = setInterval(() => {
        if (Date.now() >= until) clearInterval(timer);
        else chrome.storage.local.get("log");
    }, 500);
};
chrome.alarms.onAlarm.addListener(alarm => started.then(starts => log(`alarm ${alarm.name} ${starts}`)));

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message === "starts") {
        started.then(starts => sendResponse(starts));
        return true;
    }
    if (message?.suspendHold !== undefined) {
        suspendHold = message.suspendHold;
        started.then(starts => sendResponse(starts));
        return true;
    }
    if (message?.pollApi !== undefined) {
        pollApi(message.pollApi);
        started.then(starts => sendResponse(starts));
        return true;
    }
    // Answers late, after longer than the background may be idle.
    if (message?.holdFor !== undefined) {
        started.then(starts => setTimeout(() => sendResponse(starts), message.holdFor));
        return true;
    }
});

chrome.runtime.onConnect.addListener(port => {
    port.onMessage.addListener(() => started.then(starts => port.postMessage(starts)));
});
