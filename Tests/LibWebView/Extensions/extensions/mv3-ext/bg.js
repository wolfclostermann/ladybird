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
