#!/usr/bin/env python3
"""
offline-md.py - Download remote images from markdown files and make them local

A CLI tool that processes markdown files, downloads remote images, and updates
the markdown to reference local copies in an 'attachments' folder.

Usage:
    uv run offline-md.py path/to/file.md
    python offline-md.py path/to/file.md

Requirements: No external dependencies - uses only Python standard library.
"""
# /// script
# requires-python = ">=3.7"
# ///

import argparse
import ipaddress
import os
import re
import socket
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import List, Tuple

MAX_IMAGE_BYTES = 20 * 1024 * 1024  # 20 MB
ALLOWED_IMAGE_EXTS = {'.png', '.jpg', '.jpeg', '.gif', '.webp', '.bmp', '.ico'}
WINDOWS_RESERVED_NAMES = {
    'CON', 'PRN', 'AUX', 'NUL',
    *(f'COM{i}' for i in range(1, 10)),
    *(f'LPT{i}' for i in range(1, 10)),
}


def validate_public_url(url: str) -> None:
    """Validate scheme and ensure resolved IPs are globally routable (SSRF defense)."""
    parsed = urllib.parse.urlparse(url)
    if parsed.scheme not in ('http', 'https') or not parsed.hostname:
        raise ValueError(f"Unsupported or invalid URL: {url}")
    infos = socket.getaddrinfo(parsed.hostname, parsed.port or (443 if parsed.scheme == 'https' else 80), type=socket.SOCK_STREAM)
    if not infos:
        raise ValueError(f"Unable to resolve host: {parsed.hostname}")
    for _, _, _, _, sockaddr in infos:
        ip_obj = ipaddress.ip_address(sockaddr[0])
        if (
            ip_obj.is_private
            or ip_obj.is_loopback
            or ip_obj.is_link_local
            or ip_obj.is_multicast
            or ip_obj.is_reserved
            or ip_obj.is_unspecified
        ):
            raise ValueError(f"Blocked non-public address {ip_obj} for {parsed.hostname}")


class _SafeRedirectHandler(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        resolved_url = urllib.parse.urljoin(req.full_url, newurl)
        validate_public_url(resolved_url)
        return super().redirect_request(req, fp, code, msg, headers, resolved_url)


def extract_image_urls(content: str) -> List[Tuple[str, str]]:
    """
    Extract image URLs from markdown content.
    
    Returns list of tuples: (original_markdown_syntax, image_url)
    """
    # Pattern to match markdown images: ![alt](url) and HTML img tags
    patterns = [
        # Markdown syntax: ![alt](url)
        r'!\[([^\]]*)\]\(([^)]+)\)',
        # HTML img tags: <img src="url" ...>
        r'<img[^>]+src=["\']([^"\']+)["\'][^>]*>',
    ]
    
    matches = []
    for pattern in patterns:
        for match in re.finditer(pattern, content):
            if pattern.startswith('!'):
                # Markdown syntax
                full_match = match.group(0)
                url = match.group(2)
            else:
                # HTML img tag
                full_match = match.group(0)
                url = match.group(1)
            
            # Only process remote URLs (http/https)
            if url.startswith(('http://', 'https://')):
                matches.append((full_match, url))
    
    return matches


def sanitize_filename(url: str) -> str:
    """
    Create a safe image filename from a URL.
    """
    parsed = urllib.parse.urlparse(url)
    filename = os.path.basename(parsed.path)

    if not filename or '.' not in filename:
        path_parts = [p for p in parsed.path.split('/') if p]
        filename = path_parts[-1] if path_parts else 'image'

    # Strip unsafe/control characters and bound length
    filename = re.sub(r'[\x00-\x1f<>:"/\\|?*]', '_', filename)
    filename = filename.strip('. ')

    stem, ext = os.path.splitext(filename)
    ext = ext.lower()
    if ext not in ALLOWED_IMAGE_EXTS:
        ext = '.jpg'

    stem = stem[:100].strip('. ') or 'image'
    if stem.upper() in WINDOWS_RESERVED_NAMES:
        stem = f'_{stem}'

    return f'{stem}{ext}'


def download_image(url: str, filepath: Path, attachments_dir: Path = None) -> bool:
    """
    Download an image from a validated public URL to filepath with size limits.

    Returns True if successful, False otherwise.
    """
    try:
        validate_public_url(url)

        if attachments_dir is not None:
            resolved_dir = attachments_dir.resolve()
            resolved_file = filepath.resolve()
            if not resolved_file.is_relative_to(resolved_dir):
                raise ValueError("Refusing to write outside attachments directory")

        req = urllib.request.Request(
            url,
            headers={
                'User-Agent': 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36'
            }
        )

        opener = urllib.request.build_opener(_SafeRedirectHandler)
        with opener.open(req, timeout=30) as response:
            if response.status != 200:
                print(f"✗ HTTP {response.status} for: {url}")
                return False

            ctype = (response.headers.get('Content-Type') or '').split(';')[0].strip().lower()
            if ctype and not ctype.startswith('image/') or ctype == 'image/svg+xml':
                print(f"✗ Rejected non-raster Content-Type '{ctype}' for: {url}")
                return False

            filepath.parent.mkdir(parents=True, exist_ok=True)
            fd = os.open(str(filepath), os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o644)
            written = 0
            try:
                with os.fdopen(fd, 'wb') as f:
                    while True:
                        chunk = response.read(65536)
                        if not chunk:
                            break
                        written += len(chunk)
                        if written > MAX_IMAGE_BYTES:
                            raise ValueError(f"Image exceeds {MAX_IMAGE_BYTES} byte limit")
                        f.write(chunk)
            except Exception:
                try:
                    filepath.unlink(missing_ok=True)
                except Exception:
                    pass
                raise

            print(f"✓ Downloaded: {filepath.name}")
            return True

    except Exception as e:
        print(f"✗ Failed to download {url}: {e}")
        return False


def process_markdown_file(md_path: Path) -> bool:
    """
    Process a markdown file, downloading images and updating references.
    
    Returns True if any changes were made.
    """
    if not md_path.exists():
        print(f"Error: File {md_path} does not exist")
        return False
    
    if not md_path.suffix.lower() == '.md':
        print(f"Warning: {md_path} doesn't have .md extension")
    
    # Read the markdown file
    try:
        with open(md_path, 'r', encoding='utf-8') as f:
            content = f.read()
    except Exception as e:
        print(f"Error reading {md_path}: {e}")
        return False
    
    # Extract image URLs
    image_matches = extract_image_urls(content)
    
    if not image_matches:
        print("No remote images found in the markdown file")
        return False
    
    print(f"Found {len(image_matches)} remote image(s)")
    
    # Create attachments directory
    attachments_dir = md_path.parent / 'attachments'
    attachments_dir.mkdir(exist_ok=True)
    
    # Download images and update content
    updated_content = content
    changes_made = False
    
    for original_syntax, url in image_matches:
        filename = sanitize_filename(url)
        
        # Handle duplicate filenames
        counter = 1
        base_name, ext = os.path.splitext(filename)
        while (attachments_dir / filename).exists():
            filename = f"{base_name}_{counter}{ext}"
            counter += 1
        
        filepath = attachments_dir / filename
        
        print(f"Downloading: {url}")
        if download_image(url, filepath, attachments_dir=attachments_dir):
            # Update the markdown content
            relative_path = f"attachments/{filename}"
            
            # Replace the original syntax with local path
            if original_syntax.startswith('!['):
                # Markdown syntax: preserve alt text
                alt_match = re.match(r'!\[([^\]]*)\]', original_syntax)
                alt_text = alt_match.group(1) if alt_match else ''
                new_syntax = f"![{alt_text}]({relative_path})"
            else:
                # HTML img tag: replace src attribute
                new_syntax = re.sub(
                    r'src=["\'][^"\']+["\']',
                    f'src="{relative_path}"',
                    original_syntax
                )
            
            updated_content = updated_content.replace(original_syntax, new_syntax)
            changes_made = True
        else:
            print(f"Skipping update for failed download: {url}")
    
    # Write updated content back to file
    if changes_made:
        try:
            # Create backup
            backup_path = md_path.with_suffix(md_path.suffix + '.backup')
            md_path.rename(backup_path)
            print(f"Created backup: {backup_path}")
            
            # Write updated file
            with open(md_path, 'w', encoding='utf-8') as f:
                f.write(updated_content)
            
            print(f"✓ Updated markdown file: {md_path}")
            return True
            
        except Exception as e:
            print(f"Error writing updated file: {e}")
            # Restore backup if it exists
            if backup_path.exists():
                backup_path.rename(md_path)
                print("Restored original file from backup")
            return False
    
    return False


def main():
    """Main CLI entry point."""
    parser = argparse.ArgumentParser(
        description="Download remote images from markdown files and make them local",
        epilog="Example: uv run offline-md.py docs/my-file.md"
    )
    parser.add_argument(
        'markdown_file',
        help='Path to the markdown file to process'
    )
    parser.add_argument(
        '--dry-run',
        action='store_true',
        help='Show what would be downloaded without actually downloading'
    )
    
    args = parser.parse_args()
    
    md_path = Path(args.markdown_file)
    
    if args.dry_run:
        print("DRY RUN MODE - No files will be downloaded or modified")
        if not md_path.exists():
            print(f"Error: File {md_path} does not exist")
            sys.exit(1)
        
        try:
            with open(md_path, 'r', encoding='utf-8') as f:
                content = f.read()
        except Exception as e:
            print(f"Error reading {md_path}: {e}")
            sys.exit(1)
        
        image_matches = extract_image_urls(content)
        if image_matches:
            print(f"Would download {len(image_matches)} image(s):")
            for original_syntax, url in image_matches:
                filename = sanitize_filename(url)
                print(f"  {url} -> attachments/{filename}")
        else:
            print("No remote images found")
        return
    
    success = process_markdown_file(md_path)
    
    if success:
        print("\n✓ Successfully processed markdown file!")
        print(f"Images saved to: {md_path.parent / 'attachments'}")
    else:
        print("\n✗ No changes made or errors occurred")
        sys.exit(1)


if __name__ == '__main__':
    main()
