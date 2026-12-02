// Frames the URL after the #, and counts the tab events the page receives.
document.getElementById("framed").src = location.hash.slice(1) || "about:blank";

let updates = 0;
chrome.tabs.onUpdated.addListener(() => {
    document.documentElement.dataset.updates = ++updates;
});
