// Appended to http_client.rs by build.rs.
use super::*;

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .map(|index| u8::from_str_radix(&text[2 * index..2 * index + 2], 16).unwrap())
        .collect()
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

/// "<method> <hex url> <connect ms> <read ms> <total ms|-> <follow 0|1>
/// <hex 'name:value\n' headers|-> <hex body|->": the exchange as the
/// application sees it.
pub fn exchange(line: &str) -> String {
    let parts: Vec<&str> = line.split(' ').collect();
    let mut request = HttpRequest::get(String::from_utf8(unhex(parts[1])).unwrap());
    request.method = parts[0].to_owned();
    request.connect_timeout = Duration::from_millis(parts[2].parse().unwrap());
    request.read_timeout = Duration::from_millis(parts[3].parse().unwrap());
    request.total_timeout = (parts[4] != "-").then(|| Duration::from_millis(parts[4].parse().unwrap()));
    request.follow_redirects = parts[5] == "1";
    if parts[6] != "-" {
        for header in String::from_utf8(unhex(parts[6])).unwrap().lines() {
            let (name, value) = header.split_once(':').unwrap();
            request.headers.push((name.to_owned(), value.to_owned()));
        }
    }
    if parts[7] != "-" {
        request.body = HttpBody::Bytes(unhex(parts[7]));
    }
    let cancel = AtomicBool::new(false);
    match UreqClient::new().send(request, None, &cancel) {
        Err(error) => format!("err {error}"),
        Ok(mut response) => {
            let mut body = Vec::new();
            let read = response.body.read_to_end(&mut body);
            let headers: Vec<String> = response
                .headers
                .iter()
                .map(|(name, value)| format!("{name}={value}"))
                .collect();
            format!(
                "ok {} {:?} [{}] {} {}",
                response.status,
                response.content_length,
                headers.join(","),
                hex(&body),
                read.map_or_else(|error| format!("read-error {error}"), |_| String::from("end"))
            )
        }
    }
}
