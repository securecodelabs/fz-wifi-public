# Cipher compatibility roadmap

Updated: 2026-10-26. Applies to `wifi-cap2hashcat` and
`fz-wifi-companion`; `putty-log2pcap` is independent of security suites.

## Completed in this update

- [x] Represent the client-selected RSN security profile explicitly, including
  protocol, group/pairwise suites, AKM, PMF capabilities and descriptor version.
- [x] Require compatible descriptor types/versions when matching messages.
  Reject ambiguous client profiles sharing a candidate exchange; do not infer
  the selected profile from an AP's advertised suite list.
- [x] Support ordinary WPA2-PSK with pairwise TKIP (descriptor v1/HMAC-MD5).
- [x] Support ordinary WPA2-PSK with pairwise GCMP-128 (descriptor v2/HMAC-SHA1).
- [x] Preserve existing CCMP-128 support and original captured EAPOL bytes.
- [x] Test matching and rejection in Rust and C, plus known-password synthetic
  vectors against installed Hashcat. Record actual coverage and limitations.

Implemented combinations: TKIP/TKIP; CCMP-128 with TKIP or CCMP-128 group;
GCMP-128 with TKIP, CCMP-128 or GCMP-128 group. All require ordinary RSN-PSK.
Shared synthetic fixtures and independent Hashcat checks establish offline
compatibility; live TKIP/GCMP capture validation remains pending.

## Deferred compatibility work

- [ ] Broader group cipher combinations, especially CCMP-256/GCMP-256: accept
  only combinations supported by fixtures and a defined security profile.
- [ ] PSK-SHA256 with CCMP-128/GCMP-128: descriptor v3, SHA256 key derivation and
  AES-CMAC MIC. This is an AKM extension, not just another cipher number.
- [ ] CCMP-256/GCMP-256 pairwise profiles. Hashcat 7.1.2 hardcodes 384 derived-key
  bits in its non-FT descriptor-v3 path; prove compatibility before accepting
  SHA256 AKMs whose pairwise key changes the KDF length.
- [ ] WPA1-PSK: vendor WPA IE, descriptor type 254 and protocol-specific message
  flags/classification. WPA2 TKIP support does not imply WPA1 support.
- [ ] FT-PSK/802.11r: separate key derivation and metadata/record format, pinned to
  a tested Hashcat version. Current upstream FT support differs from 7.1.2.
- [ ] Recognize/report BIP-CMAC/BIP-GMAC management ciphers separately from data
  encryption; retain PMF protections and distinguish advertised vs negotiated PMF.
- [ ] Typed unsupported-profile diagnostics on Flipper and converter reports.
- [ ] PMKID export as a separate feature with its own AKM-aware validation.

SAE, OWE and enterprise authentication must not be treated as ordinary PSK
profiles. A WPA2/WPA3 transition AP is exportable through the PSK path only when
the captured client selected a supported PSK profile. Four message indicators
alone do not establish a supported or cryptographically verified exchange.

## Validation requirements for each extension

Use synthetic/public fixtures with explicit provenance. Cover supported profile
matrices, vendor/unknown selectors, malformed and ambiguous IEs, wrong AKMs and
descriptor versions, replay/time/nonce conflicts, different clients/attempts,
and unchanged EAPOL bytes. Compare C/Rust verdicts and independently verify MICs.
Never add real user captures or recovered passwords as repository fixtures.

## References

- [hostap authentication implementation](https://raw.githubusercontent.com/freebsd/freebsd-src/main/contrib/wpa/src/ap/wpa_auth.c)
- [Hashcat 7.1.2 mode 22000](https://github.com/hashcat/hashcat/blob/v7.1.2/src/modules/module_22000.c)
- [Current upstream mode 22000](https://github.com/hashcat/hashcat/blob/master/src/modules/module_22000.c)
