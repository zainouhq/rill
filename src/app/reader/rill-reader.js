// Injected into every article document by the QML ArticleView (ApplicationWorld).
(function () {
  const root = () => document.scrollingElement || document.documentElement;
  const atEnd = () => root().scrollTop + window.innerHeight >= root().scrollHeight - 2;
  window.rill = {
    atEnd,
    pageDown() {
      if (atEnd()) return true;
      window.scrollBy({ top: window.innerHeight * 0.9, behavior: "smooth" });
      return false;
    },
    pageUp() {
      window.scrollBy({ top: -window.innerHeight * 0.9, behavior: "smooth" });
      return root().scrollTop <= 0;
    },
  };
})();
