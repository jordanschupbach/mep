# Refresh the timestamp so Make does not see the normalized tar date as stale.
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${destination}" PATTERNS parser.c TOUCH)
