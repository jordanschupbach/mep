
local({
    if (!requireNamespace("jsonlite", quietly = TRUE)) {
        cat("mep R kernel: the jsonlite package is required (install.packages('jsonlite'))\n", file = stderr())
        quit(save = "no", status = 1)
    }
    # The protocol goes to the process's real stdout. User output goes to
    # R's stdout() connection, which each run sinks into a text
    # connection, so a cat() in a chunk can never corrupt a protocol line.
    proto <- file("/dev/stdout", "w", raw = TRUE)
    input <- file("stdin", "r")
    emit <- function(msg) {
        writeLines(jsonlite::toJSON(msg, auto_unbox = TRUE, null = "null", digits = NA), proto)
        flush(proto)
    }
    count <- 0L
    fig_dir <- ""
    png_type <- if (isTRUE(capabilities("cairo"))) "cairo" else getOption("bitmapType")
    open_device <- function() {
        grDevices::png(file.path(fig_dir, "fig_%03d.png"), width = 7, height = 5, units = "in",
                       res = 100, type = png_type)
    }
    # A plot after the chunk's own dev.off() would otherwise open
    # Rplots.pdf; route any new device into this run's figure folder.
    options(device = function(...) open_device(), width = 80)

    run <- function(id, code) {
        count <<- count + 1L
        fig_dir <<- file.path(tempdir(), sprintf("mep_fig_%d", id))
        dir.create(fig_dir, showWarnings = FALSE)
        open_device()
        captured <- character()
        out <- textConnection("captured", "w", local = TRUE)
        sink(out)
        sent <- 0L
        flush_out <- function(final = FALSE) {
            if (final) {
                while (sink.number() > 0) sink()
                close(out)
            }
            if (length(captured) > sent) {
                text <- paste0(paste(captured[(sent + 1L):length(captured)], collapse = "\n"), "\n")
                sent <<- length(captured)
                emit(list(type = "stream", id = id, name = "stdout", text = text))
            }
        }
        stderr_text <- function(text) {
            flush_out()
            emit(list(type = "stream", id = id, name = "stderr", text = text))
        }
        report_error <- function(e) {
            flush_out()
            msg <- conditionMessage(e)
            call <- conditionCall(e)
            # A top-level stop() reports the driver's own eval() as its
            # call; R's console says plain "Error:" there, and so does this.
            if (is.call(call) && identical(call[[1]], quote(eval))) call <- NULL
            head <- if (is.null(call)) "Error: " else paste0("Error in ", deparse(call, nlines = 1L), ": ")
            emit(list(type = "error", id = id, ename = "Error", evalue = msg, traceback = list(paste0(head, msg))))
        }
        exprs <- tryCatch(parse(text = code, keep.source = FALSE), error = function(e) {
            report_error(simpleError(conditionMessage(e)))
            NULL
        })
        for (ex in exprs) {
            ok <- withCallingHandlers(
                tryCatch({
                    r <- withVisible(eval(ex, envir = globalenv()))
                    if (r$visible) print(r$value)
                    TRUE
                }, error = function(e) {
                    report_error(e)
                    FALSE
                }, interrupt = function(i) {
                    flush_out()
                    emit(list(type = "error", id = id, ename = "Interrupted", evalue = "",
                              traceback = list("Interrupted")))
                    FALSE
                }),
                message = function(m) {
                    stderr_text(conditionMessage(m))
                    invokeRestart("muffleMessage")
                },
                warning = function(w) {
                    stderr_text(paste0("Warning: ", conditionMessage(w), "\n"))
                    invokeRestart("muffleWarning")
                })
            if (!isTRUE(ok)) break
        }
        flush_out(final = TRUE)
        grDevices::graphics.off()
        for (f in sort(list.files(fig_dir, pattern = "\\.png$", full.names = TRUE))) {
            size <- file.info(f)$size
            if (!is.na(size) && size > 0) {
                emit(list(type = "display_data", id = id, text = NULL,
                          png = jsonlite::base64_enc(readBin(f, "raw", size))))
            }
        }
        unlink(fig_dir, recursive = TRUE)
        emit(list(type = "done", id = id, execution_count = count))
    }

    emit(list(type = "ready", python = R.version.string))
    repeat {
        line <- tryCatch(readLines(input, n = 1L, warn = FALSE), interrupt = function(i) "")
        if (length(line) == 0L) break
        if (!nzchar(line)) next
        req <- tryCatch(jsonlite::fromJSON(line, simplifyVector = FALSE), error = function(e) NULL)
        if (is.null(req)) next
        if (identical(req$op, "shutdown")) break
        if (identical(req$op, "execute")) run(as.integer(req$id), paste(unlist(req$code), collapse = "\n"))
    }
    quit(save = "no")
})
