// A classic service worker loads more scripts with importScripts(), as webpack's chunks do, but only its own.
let outside;
try {
    importScripts("https://example.com/outside.js");
    outside = "loaded";
} catch (error) {
    outside = error.name;
}
importScripts("lib.js");
chrome.storage.local.set({ imported: self.libraryLoaded ?? "no", outside });

// The test chooses items of the menus the extension adds, and of the windows it opens.
chrome.contextMenus.onClicked.addListener((info, tab) => {
    chrome.storage.local.set({
        lastClick: { menuItemId: info.menuItemId, checked: info.checked ?? null, pageUrl: info.pageUrl, tabUrl: tab?.url ?? null },
    });
});
chrome.windows.onRemoved.addListener(windowId => chrome.storage.local.set({ removedWindow: windowId }));
const focusChanges = [];
chrome.windows.onFocusChanged.addListener(windowId => {
    focusChanges.push(windowId);
    chrome.storage.local.set({ focusChanges });
});
