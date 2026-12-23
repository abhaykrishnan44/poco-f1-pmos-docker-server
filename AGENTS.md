# Agent guidance

Read README.md and HANDOVER.md before changing build or recovery code.

- Treat the phone as a live device. Inspect state over USB first and record checksums before any write.
- Keep Android data and partition tables intact. Do not flash, repartition or reboot without authorization for the specific operation.
- Use the exact pinned boot profile. Stop on checksum or device mismatches. Preserve a verified off-device recovery image.
- Keep raw backups, private SSH keys, credentials, Wi-Fi settings and transcripts outside Git. Never commit files from local/ or a phone dump.
- Keep logs in RAM where practical. Vendor modem/Wi-Fi services may trigger hardware resets even in a namespace.
- Update HANDOVER.md with verified results, limits and rollback instructions. Distinguish device observations from assumptions.
- Test shell syntax, Python packing guards and build inputs before publishing. The prebuilt selector guard must match the compressed kernel.
- Do not assume a rebuilt kernel matches the tested binary. Review and test recovery guards before changing them.
