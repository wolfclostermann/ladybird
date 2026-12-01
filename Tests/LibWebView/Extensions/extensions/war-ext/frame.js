// Tells the page that frames this one that it loaded, from a file, as the extension's pages may run no inline script.
parent.postMessage(location.pathname.slice(1) + " loaded", "*");
