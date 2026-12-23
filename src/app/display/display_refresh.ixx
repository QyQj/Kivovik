export module kivovik.display_refresh;

import kivovik.session;

namespace kivovik {
// Call once before Qt can create any swap chains or start waiting for vblank.
export DisplayRefresh configureDisplayRefresh();
}
