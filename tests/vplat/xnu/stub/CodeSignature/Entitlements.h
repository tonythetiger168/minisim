/*
 * CodeSignature/Entitlements.h - a stand-in for a header Apple does not
 * publish with XNU, for mvplat's XNU boot probe: the browser-engine
 * entitlement names XNU checks (bsd/kern/kern_exec.c, bsd/net/necp_client.c),
 * as Apple's BrowserEngineKit documentation lists them.
 */
#ifndef MVPLAT_STUB_CS_ENTITLEMENTS_H
#define MVPLAT_STUB_CS_ENTITLEMENTS_H
#define kCSWebBrowserHostEntitlement "com.apple.developer.web-browser-engine.host"
#define kCSWebBrowserNetworkEntitlement "com.apple.developer.web-browser-engine.networking"
#define kCSWebBrowserGPUEntitlement "com.apple.developer.web-browser-engine.rendering"
#define kCSWebBrowserWebContentEntitlement "com.apple.developer.web-browser-engine.webcontent"
#endif
