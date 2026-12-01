// The test packs this folder into .crx files of several versions, served by a stand-in for the Chrome Web Store.
chrome.runtime.onUpdateAvailable.addListener(details => {
    chrome.storage.local.set({ updateAvailable: details.version });
});

chrome.runtime.onInstalled.addListener(details => {
    chrome.storage.local.set({ installed: { reason: details.reason, previousVersion: details.previousVersion ?? null } });
});

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message === "version") sendResponse(chrome.runtime.getManifest().version);
});
