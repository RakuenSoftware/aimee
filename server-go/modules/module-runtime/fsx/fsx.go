package fsx

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"syscall"
)

// WriteFileAtomic writes data to path via a temporary file in the same
// directory, optionally setting perm, fsyncing the temp file, closing it,
// atomically renaming it into place, and optionally fsyncing the parent
// directory.
func WriteFileAtomic(path string, data []byte, perm os.FileMode, tempPattern string, syncParent bool) error {
	dir := filepath.Dir(path)
	if tempPattern == "" {
		tempPattern = "." + filepath.Base(path) + ".*.tmp"
	}
	tmp, err := os.CreateTemp(dir, tempPattern)
	if err != nil {
		return err
	}
	tmpPath := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpPath)
		}
	}()
	if perm != 0 {
		if err := tmp.Chmod(perm); err != nil {
			_ = tmp.Close()
			return err
		}
	}
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpPath, path); err != nil {
		return err
	}
	cleanup = false
	if syncParent {
		if err := SyncDir(dir); err != nil {
			return err
		}
	}
	return nil
}

// WriteFileExclusive durably creates path via a temporary file + hard link so
// an existing file at path is never overwritten. Returns created=false, nil
// when path already existed.
func WriteFileExclusive(path string, data []byte, perm os.FileMode, tempPattern string, syncParent bool) (bool, error) {
	dir := filepath.Dir(path)
	if tempPattern == "" {
		tempPattern = "." + filepath.Base(path) + ".*.tmp"
	}
	tmp, err := os.CreateTemp(dir, tempPattern)
	if err != nil {
		return false, err
	}
	tmpPath := tmp.Name()
	defer os.Remove(tmpPath)
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return false, err
	}
	if perm != 0 {
		if err := tmp.Chmod(perm); err != nil {
			_ = tmp.Close()
			return false, err
		}
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return false, err
	}
	if err := tmp.Close(); err != nil {
		return false, err
	}
	if err := os.Link(tmpPath, path); err != nil {
		if errors.Is(err, os.ErrExist) {
			return false, nil
		}
		return false, err
	}
	if syncParent {
		if err := SyncDir(dir); err != nil {
			return true, err
		}
	}
	return true, nil
}

// SyncDir fsyncs a directory path so renames within it survive power loss.
// Filesystems such as SmoothFS make file fsync durable while rejecting fsync
// on directory descriptors with EINVAL or ENOTSUP; treat those explicit
// unsupported results as a portable fallback.
func SyncDir(dirPath string) error {
	dir, err := os.Open(dirPath)
	if err != nil {
		return fmt.Errorf("open directory for sync: %w", err)
	}
	syncErr := dir.Sync()
	closeErr := dir.Close()
	if syncErr != nil {
		if errors.Is(syncErr, syscall.EINVAL) || errors.Is(syncErr, syscall.ENOTSUP) {
			return closeErr
		}
		return syncErr
	}
	return closeErr
}
