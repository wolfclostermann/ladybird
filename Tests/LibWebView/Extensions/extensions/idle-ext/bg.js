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
chrome.runtime.onSuspend.addListener(() => started.then(starts => log(`suspend ${starts}`)));
chrome.alarms.onAlarm.addListener(alarm => started.then(starts => log(`alarm ${alarm.name} ${starts}`)));

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message === "starts") {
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
