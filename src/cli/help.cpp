// rtimer's help, as the Rust tool's clap 4 definition prints it (its
// layouts, trailing spaces included, are clap's own).

#include "cli/args.h"

namespace ghostrun::cli {

QString topHelp()
{
    return QString::fromUtf8(R"(Resolve Timer run database tools

Usage: rtimer [OPTIONS] <COMMAND>

Commands:
  courses          List configured courses
  validate-db      Validate database consistency
  normalize-db     Fill derived fields in the database
  runs             List committed run records
  stats            Show course timing statistics
  overlay-payload  Print overlay payload JSON from a marker CSV
  overlay-text     Print final overlay text preview
  render           Render the overlay to a transparent video file (needs ffmpeg)
  auto-markers     Place a clip's markers by matching its footage to a reference run (needs ffmpeg)
  help             Print this message or the help of the given subcommand(s)

Options:
      --db <DB>  Path to timer YAML database [default: timer_db.yaml]
  -h, --help     Print help
)");
}

QString helpHelp()
{
    return QString::fromUtf8(R"(Print this message or the help of the given subcommand(s)

Usage: rtimer help [COMMAND]...

Arguments:
  [COMMAND]...  Print help for the subcommand(s)
)");
}

QString commandHelp(const QString &command)
{
    if (command == u"courses") {
        return QString::fromUtf8(R"(List configured courses

Usage: rtimer courses [OPTIONS]

Options:
      --db <DB>  Path to timer YAML database [default: timer_db.yaml]
  -h, --help     Print help
)");
    }
    if (command == u"validate-db") {
        return QString::fromUtf8(R"(Validate database consistency

Usage: rtimer validate-db [OPTIONS]

Options:
      --db <DB>  Path to timer YAML database [default: timer_db.yaml]
  -h, --help     Print help
)");
    }
    if (command == u"normalize-db") {
        return QString::fromUtf8(R"(Fill derived fields in the database

Usage: rtimer normalize-db [OPTIONS]

Options:
      --db <DB>  Path to timer YAML database [default: timer_db.yaml]
  -h, --help     Print help
)");
    }
    if (command == u"runs") {
        return QString::fromUtf8(R"(List committed run records

Usage: rtimer runs [OPTIONS]

Options:
      --course <COURSE>  Only show runs for this course ID
      --db <DB>          Path to timer YAML database [default: timer_db.yaml]
  -h, --help             Print help
)");
    }
    if (command == u"stats") {
        return QString::fromUtf8(R"(Show course timing statistics

Usage: rtimer stats [OPTIONS] --course <COURSE>

Options:
      --course <COURSE>  Course ID
      --db <DB>          Path to timer YAML database [default: timer_db.yaml]
      --json             Print machine-readable JSON
  -h, --help             Print help
)");
    }
    if (command == u"overlay-payload") {
        return QString::fromUtf8(R"(Print overlay payload JSON from a marker CSV

Usage: rtimer overlay-payload [OPTIONS] --course <COURSE> --markers <MARKERS> --filename <FILENAME> --fps <FPS>

Options:
      --course <COURSE>              Course ID
      --db <DB>                      Path to timer YAML database [default: timer_db.yaml]
      --markers <MARKERS>            CSV with name,frame columns
      --filename <FILENAME>          
      --fps <FPS>                    
      --clip-id <CLIP_ID>            
      --date <DATE>                  
      --capture-time <CAPTURE_TIME>  
      --source-path <SOURCE_PATH>    
      --mode <MODE>                  [default: best_lap] [possible values: best_lap, optimal]
  -h, --help                         Print help
)");
    }
    if (command == u"overlay-text") {
        return QString::fromUtf8(R"(Print final overlay text preview

Usage: rtimer overlay-text [OPTIONS] --course <COURSE> --markers <MARKERS> --filename <FILENAME> --fps <FPS>

Options:
      --course <COURSE>              Course ID
      --db <DB>                      Path to timer YAML database [default: timer_db.yaml]
      --markers <MARKERS>            CSV with name,frame columns
      --filename <FILENAME>          
      --fps <FPS>                    
      --clip-id <CLIP_ID>            
      --date <DATE>                  
      --capture-time <CAPTURE_TIME>  
      --source-path <SOURCE_PATH>    
      --mode <MODE>                  [default: best_lap] [possible values: best_lap, optimal]
  -h, --help                         Print help
)");
    }
    if (command == u"render") {
        return QString::fromUtf8(R"(Render the overlay to a transparent video file (needs ffmpeg)

Usage: rtimer render [OPTIONS] --course <COURSE> --markers <MARKERS> --filename <FILENAME> --fps <FPS> --out <OUT>

Options:
      --course <COURSE>              Course ID
      --db <DB>                      Path to timer YAML database [default: timer_db.yaml]
      --markers <MARKERS>            CSV with name,frame columns
      --filename <FILENAME>          
      --fps <FPS>                    
      --clip-id <CLIP_ID>            
      --date <DATE>                  
      --capture-time <CAPTURE_TIME>  
      --source-path <SOURCE_PATH>    
      --mode <MODE>                  [default: best_lap] [possible values: best_lap, optimal]
      --out <OUT>                    Output file: .mov for ProRes 4444 with alpha; .png with --still
      --source <SOURCE>              The clip the overlay goes over: its size, frame rate and timecode are used
      --size <SIZE>                  Frame size without --source [default: 3840x2160]
      --pre-roll <PRE_ROLL>          Seconds of empty frames before the start marker [default: 1]
      --hold <HOLD>                  Seconds to hold the final times after the finish marker [default: 5]
      --still <STILL>                Write only this clip frame, as an image
      --jobs <JOBS>                  ffmpeg processes to split the render across (default: planned from cores and free memory)
      --threads <THREADS>            Encoder threads in each (default: planned from cores and free memory)
  -h, --help                         Print help
)");
    }
    if (command == u"auto-markers") {
        return QString::fromUtf8(
            R"(Place a clip's markers by matching its footage to a reference run (needs ffmpeg)

Usage: rtimer auto-markers [OPTIONS] --clip <CLIP>

Options:
      --db <DB>
          Path to timer YAML database [default: timer_db.yaml]
      --reference-run <REFERENCE_RUN>
          Stored run whose markers to copy
      --reference-markers <REFERENCE_MARKERS>
          Marker CSV (name,frame) for the reference clip, instead of a stored run
      --reference-clip <REFERENCE_CLIP>
          The reference run's clip (default: the stored run's source_path)
      --course <COURSE>
          Course ID (default: the reference run's)
      --clip <CLIP>
          The clip to place markers in
      --out <OUT>
          Write the marker CSV here instead of to standard output
      --cache-dir <CACHE_DIR>
          Where decoded clips are kept for next time (default: your cache folder)
      --no-cache
          Don't read or write the cache
  -h, --help
          Print help
)");
    }
    return {};
}

} // namespace ghostrun::cli
