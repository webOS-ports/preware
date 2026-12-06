/*jslint sloppy: true */
/*global enyo, preware, navigator, window */

// Differences between LuneOS and legacy (Palm/HP) webOS 2.x/3.x.
enyo.singleton({
    name: "preware.Platform",
    // legacy webOS user agents contain "webOS/2.2.4" (phones) or "hpwOS/3.0.5" (TouchPad)
    isLegacy: /hpwOS\/|webOS\/[1-3]\./.test(navigator.userAgent),
    // Package types that change the operating system rather than add to it: themes
    // and patches rewrite the stock apps' files, OS applications and daemons replace
    // them, kernels replace the kernel. They are made for legacy webOS, and LuneOS
    // reports itself as webOS 3.0.5, so the version filter lets the 3.0.x ones
    // through. On LuneOS the system is read-only and replaced as a whole by an
    // update, and org.webosports.service.ipkg runs package scripts confined, so
    // they could not write there anyway. Not offered on LuneOS
    // (PackagesModel.loadPackage).
    systemTypes: ["Theme", "Patch", "OS Application", "OS Daemon", "Kernel", "Kernel Module"],
    // legacy webOS uses the package manager service installed by the original Preware.
    serviceName: function () {
        return this.isLegacy ? "org.webosinternals.ipkgservice" : "org.webosports.service.ipkg";
    }
});

// The legacy WebKit (534.6) intermittently fails to paint composited layers holding
// long lists (the package list panel stays blank), so don't use 3D acceleration there.
if (preware.Platform.isLegacy) {
    enyo.dom.accelerando = false;
}
