
options(useFancyQuotes = FALSE)
args <- commandArgs(trailingOnly = TRUE)
topic <- args[[1L]]
explicit <- args[[2L]]
mode <- args[[3L]]
member <- mode == "member" || startsWith(mode, "method")
# A `x$name` whose class is unknown: the `$name(...)` entries of the listed
# packages' pages (R6 classes document their methods as `$name(args)` items).
# "method:Cls" keeps only class Cls's page.
if (startsWith(mode, "method")) {
  only <- sub("^method:?", "", mode)
  needle <- paste0("$", topic, "(")
  for (pkg in args[-(1:3)]) {
    db <- tryCatch(tools::Rd_db(pkg), error = function(e) list())
    blocks <- character()
    for (rd in db) {
      name <- tools:::.Rd_get_metadata(rd, "name")
      if (nzchar(only) && !identical(name, only)) next
      if (!any(grepl(needle, as.character(rd), fixed = TRUE))) next
      text <- capture.output(tools::Rd2txt(rd, options = list(width = 90, underline_titles = FALSE)))
      stripped <- sub("^\\s*([^$[:space:]]+\\s+)?", "", text)
      head <- which(startsWith(stripped, needle))[1L]
      if (is.na(head)) next
      indent <- function(line) nchar(line) - nchar(sub("^\\s+", "", line))
      end <- head
      while (end < length(text) && (!nzchar(trimws(text[end + 1L])) || indent(text[end + 1L]) > indent(text[head])))
        end <- end + 1L
      body <- if (end > head) sub(strrep(" ", indent(text[head])), "  ", text[(head + 1L):end], fixed = TRUE) else character()
      while (length(body) && !nzchar(trimws(body[length(body)]))) body <- body[-length(body)]
      blocks <- c(blocks, paste(c(paste0(name, stripped[head]), body), collapse = "\n"))
    }
    if (length(blocks)) {
      cat(topic, "\n\nPackage: ", pkg, "\n\n", sep = "")
      cat(blocks, sep = "\n\n")
      cat("\n")
      quit(status = 0L)
    }
  }
  quit(status = 0L)
}
lookup <- function(pkg = NULL, all = FALSE) {
  tryCatch(suppressWarnings(suppressMessages(
    do.call(utils::help, list(topic = topic, package = pkg,
                             try.all.packages = all, help_type = "text"))
  )), error = function(e) character())
}
h <- character()
if (nzchar(explicit)) {
  h <- lookup(explicit)
} else {
  for (pkg in args[-(1:3)]) {
    h <- lookup(pkg)
    if (length(h)) break
  }
  # A `x$name` member is only looked up in the script's own packages.
  if (!length(h) && !member) h <- lookup()
  if (!length(h) && !member) h <- lookup(all = TRUE)
}
if (!length(h)) quit(status = 0L)
if (length(h) > 1L) {
  pkgs <- basename(dirname(dirname(as.character(h))))
  cat(topic, "\n\nHelp is available in multiple packages; qualify the name:\n", sep = "")
  cat(paste0(pkgs, "::", topic), sep = "\n")
} else {
  pkg <- basename(dirname(dirname(as.character(h))))
  text <- capture.output(tools::Rd2txt(utils:::.getHelpFile(h),
                          options = list(width = 90, underline_titles = FALSE)))
  cat(topic, "\n\nPackage: ", pkg, "\n\n", sep = "")
  cat(text, sep = "\n")
}
