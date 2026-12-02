"""The converters, one module per family of files. Importing this package
registers them; the order of the imports is the order they are tried in, so
the catch-all comes last."""

from . import system  # noqa: F401
from . import audio  # noqa: F401
from . import texture  # noqa: F401
from . import musyx  # noqa: F401
from . import rel  # noqa: F401
from . import encrypted  # noqa: F401
from . import scene  # noqa: F401
from . import archives  # noqa: F401
from . import generated  # noqa: F401
from . import fallback  # noqa: F401
