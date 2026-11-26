//! Windows keyboard delivery companion process.

use std::process::ExitCode;

const HELP: &str = "Usage: inputnext-keyboard.exe <pipe-name> <nonce-lower-hex32> <parent-pid-decimal> <parent-creation-filetime-u64-decimal>\n       inputnext-keyboard.exe --help\n\nRuns a single-session keyboard delivery endpoint for its verified parent process.\n";

#[cfg(windows)]
mod windows;

fn main() -> ExitCode {
    let arguments: Vec<_> = std::env::args_os().skip(1).collect();
    if arguments.len() == 1 && arguments[0] == "--help" {
        print!("{HELP}");
        return ExitCode::SUCCESS;
    }

    #[cfg(windows)]
    {
        match windows::run(&arguments) {
            Ok(()) => ExitCode::SUCCESS,
            Err(error) => {
                eprintln!("inputnext-keyboard: {error}");
                ExitCode::FAILURE
            }
        }
    }

    #[cfg(not(windows))]
    {
        let _ = arguments;
        eprintln!("inputnext-keyboard is supported only on Windows");
        ExitCode::FAILURE
    }
}
