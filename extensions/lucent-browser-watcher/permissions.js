const api = typeof browser !== "undefined" ? browser : chrome;
const SITE_ORIGINS = ["*://*/*"];

const title = document.getElementById("title");
const text = document.getElementById("text");
const grant = document.getElementById("grant");

function showGranted() {
  title.textContent = "Site access granted";
  text.textContent = "Lucent Guard can now show the block overlay. You can close this tab.";
  grant.hidden = true;
  setTimeout(() => window.close(), 1200);
}

api.permissions.contains({ origins: SITE_ORIGINS }).then((ok) => {
  if (ok) showGranted();
}).catch(() => {});

grant.addEventListener("click", () => {
  // Must be called synchronously from the click so the browser treats it as a user action.
  api.permissions.request({ origins: SITE_ORIGINS }).then((ok) => {
    if (ok) showGranted();
  }).catch(() => {});
});
