# Signing the Windows builds

Windows 11's Smart App Control blocks a plug-in, a program or an installer that is neither signed nor known to Microsoft's cloud service, and [offers no exception for a single app](https://support.microsoft.com/windows/smart-app-control-faq-285ea03d-fa88-4d56-882e-6698afdb7003). So CI can sign every Windows binary with [Azure Artifact Signing](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart). **It is off until the setup below is done**: with no `SIGNING_ACCOUNT` variable the signing jobs are skipped and the builds go out unsigned, as they do on forks and pull requests.

## What CI does

1. **sign-plugins** signs the VST3, CLAP, VST2, DXi and standalone, 64-bit and 32-bit, in the plug-in job's artifacts.
2. **installer** packs those signed files.
3. **sign-installers** signs the Windows installer and the console.

Both signing jobs are `.github/workflows/sign.yml`, called from `build.yml` on `main` and on `v*` tags. It checks that every Windows binary carries a valid, timestamped signature, and a failure fails the build, so no release or nightly goes out half signed. Nightlies and the updater need nothing of their own: both take what this build made, and the hashes are taken after signing.

## Who can be the signer

The verified legal name of the signer is what Windows shows as the publisher. Microsoft accepts:

- **An individual** in the United States or Canada, with a government photo ID. The Azure subscription's billing account must be of type Individual, in that same legal name.
- **An organization** in the US, Canada, the EU, the UK and [some other countries](https://learn.microsoft.com/en-us/azure/artifact-signing/quickstart), with its registration details and an email address on its own domain.

Validation takes from 1 to 30 business days, and the Basic tier costs about $10 a month.

## Setup, once

**In Azure**, by the signer:

1. Take a paid subscription and register the resource provider `Microsoft.CodeSigning` in it.
2. Create an Artifact Signing account, tier Basic. Note its name and its region's endpoint, such as `https://eus.codesigning.azure.net` for East US.
3. Give yourself the role **Artifact Signing Identity Verifier** and, in the portal, request a Public identity validation.
4. Once it is approved, create a certificate profile of type **Public Trust**.
5. In Microsoft Entra ID, register an app for CI, and add a federated credential to it with issuer `https://token.actions.githubusercontent.com`, audience `api://AzureADTokenExchange` and this subject:

   ```
   repo:musicastudio@327635404/FSVR@1368589288:environment:windows-signing
   ```

   The numbers are the owner's and the repository's ids. GitHub puts them in for repositories made after 15 July 2026, so the form without them, which older guides show, does not match. `gh api repos/musicastudio/FSVR/actions/oidc/customization/sub` prints the part before `:environment`.
6. On the certificate profile, give that app the role **Artifact Signing Certificate Profile Signer**, and no other role anywhere.

**On GitHub**, by an admin of the repository:

1. Under Settings > Environments, create `windows-signing`. Limit its deployment branches and tags to the branch `main` and the tags `v*`. This is what keeps any other branch from signing.
2. Under Settings > Secrets and variables > Actions > Variables, add these as repository variables. None is a secret: CI logs in with a short-lived token from GitHub, so there is no password to store or renew.

   | Variable | Value |
   |---|---|
   | `AZURE_CLIENT_ID` | the app's Application (client) ID |
   | `AZURE_TENANT_ID` | the Directory (tenant) ID |
   | `AZURE_SUBSCRIPTION_ID` | the subscription's ID |
   | `SIGNING_ENDPOINT` | the account's regional endpoint |
   | `SIGNING_PROFILE` | the certificate profile's name |
   | `SIGNING_ACCOUNT` | the signing account's name. **Add it last: it turns signing on** |

3. Run the build workflow on `main` by hand, and check that both signing jobs pass before the next release. To turn signing off again, delete `SIGNING_ACCOUNT`.

## What signing does not do

SmartScreen can still say that a new download is not commonly downloaded, until enough people have run it. An EV certificate, which costs more, [no longer avoids that](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/code-signing-options). The macOS builds need an Apple certificate and notarization, which this does not touch.
