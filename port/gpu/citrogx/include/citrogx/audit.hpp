#ifndef CITROGX_AUDIT_HPP
#define CITROGX_AUDIT_HPP

namespace citrogx {
// Keep CPU copies of command lists for stall reports until stop().
// Return false if the renderer is inactive or allocation fails.
bool auditLists();
} // namespace citrogx

#endif
