// Appended to dev_links.rs by build.rs.
pub fn set_default(contents: &str, mime: &str, handler: Option<&str>) -> String {
    super::set_default(contents, mime, handler)
}

pub fn exec_arg(value: &str) -> String {
    super::desktop_exec_arg(value)
}
