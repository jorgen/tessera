// A worker whose .wasm does not come says so: the page hears of an error, but not of this.
Module['onAbort'] = (what) => self.postMessage({failed : String(what)});
Module['locateFile'] = (name) => name + self.location.search;
