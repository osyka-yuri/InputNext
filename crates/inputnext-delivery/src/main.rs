//! Windows system input delivery companion process.

use std::process::ExitCode;

const HELP: &str = "Usage: inputnext-delivery.exe <pipe-name> <nonce-lower-hex32> <parent-pid-decimal> <parent-creation-filetime-u64-decimal>\n       inputnext-delivery.exe --help\n\nRuns a single-session system input delivery endpoint for its verified parent process.\n";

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
                eprintln!("inputnext-delivery: {error}");
                ExitCode::FAILURE
            }
        }
    }

    #[cfg(not(windows))]
    {
        let _ = arguments;
        eprintln!("inputnext-delivery is supported only on Windows");
        ExitCode::FAILURE
    }
}
