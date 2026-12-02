/* Unpacking a portable Linux update archive (.tar.gz) the way the Rust host
 * does with the `tar` 0.4.46 and `flate2` crates: regular files, folders and
 * relative symlinks that stay inside the archive; never owners, setuid bits,
 * extended attributes, hard links or device files. Gzip through the system
 * zlib; ustar, GNU (long names and links) and pax (path, linkpath, size). */
#ifndef PAM_HOST_TAR_GZ_H
#define PAM_HOST_TAR_GZ_H

/* `extract_tar_gz`: NULL, or the message updater.rs gives. */
char *pam_extract_tar_gz(const char *archive, const char *destination);

#endif
