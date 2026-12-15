# This list of package files doesn't include task.py because that's provided
# by the C module.
#
# The optional profiler is frozen with include(..., profile=True).
options.defaults(profile=False)

package(
    "asyncio",
    (
        "__init__.py",
        "core.py",
        "event.py",
        "funcs.py",
        "lock.py",
        "queue.py",
        "stream.py",
    )
    + (("profile.py",) if options.profile else ()),
    base_path="..",
    opt=3,
)

# Backwards-compatible uasyncio module.
module("uasyncio.py", opt=3)
