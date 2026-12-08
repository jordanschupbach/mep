
local R = mep.snippets.r
local P = mep.snippets.py

-- Regression
R.anlm = {'fit <- lm(Petal.Width ~ Petal.Length, data = iris)', 'summary(fit)',
          'plot(Petal.Width ~ Petal.Length, data = iris, col = Species)', 'abline(fit)', '$0'}
P.anlm = {'import matplotlib.pyplot as plt, statsmodels.api as sm', 'from sklearn.datasets import load_iris',
          'X, y = load_iris(return_X_y=True)', 'fit = sm.OLS(X[:, 3], sm.add_constant(X[:, 2])).fit()',
          'print(fit.summary())', 'plt.scatter(X[:, 2], X[:, 3], c=y)', 'plt.plot(X[:, 2], fit.fittedvalues, "k")',
          'plt.show()', '$0'}
R.anlogit = {'fit <- glm(am ~ wt, family = binomial, data = mtcars)', 'summary(fit)', 'plot(am ~ wt, data = mtcars)',
             'curve(predict(fit, data.frame(wt = x), type = "response"), add = TRUE)', '$0'}
P.anlogit = {'import matplotlib.pyplot as plt, numpy as np, statsmodels.api as sm',
             'from sklearn.datasets import load_iris', 'X, y = load_iris(return_X_y=True)',
             'x, virginica = X[50:, 0], (y[50:] == 2).astype(int)', 'fit = sm.Logit(virginica, sm.add_constant(x)).fit()',
             'print(fit.summary())', 'xs = np.linspace(x.min(), x.max())',
             'plt.scatter(x, virginica)', 'plt.plot(xs, fit.predict(sm.add_constant(xs)), "k")', 'plt.show()', '$0'}
R.anloess = {'fit <- loess(dist ~ speed, data = cars)', 'plot(dist ~ speed, data = cars)',
             'lines(cars$speed, predict(fit))', '$0'}
P.anloess = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_diabetes',
             'from statsmodels.nonparametric.smoothers_lowess import lowess', 'X, y = load_diabetes(return_X_y=True)',
             'fit = lowess(y, X[:, 2])', 'plt.scatter(X[:, 2], y, s=5)', 'plt.plot(fit[:, 0], fit[:, 1], "k")',
             'plt.show()', '$0'}

-- Regression splines on one simulated curve, y = sin(20 / (x + 0.25)) + N(0, 0.2^2)
-- on [0, 1]: fast near 0, slow near 1. 30 unpenalized B-splines are smooth on
-- the right but miss the left; 100 P-splines, smoothed by one global penalty,
-- follow the left and wiggle a little on the right. Each plots the data, the
-- true curve (dashed) and the fit (red). The *dm pair fits with datamunge's
-- BSplineRegression / PSplineRegression (the dm*flake shells); its GCV picks
-- lambda ~ 0.003 here, the hand-rolled Python anps's default.
local function cat(...)
  local out = {}
  for _, t in ipairs({...}) do for _, l in ipairs(t) do out[#out + 1] = l end end
  return out
end
local Rsim = {'set.seed(1)', 'f <- function(x) sin(20 / (x + 0.25))', 'x <- sort(runif(500))',
              'y <- f(x) + rnorm(500, sd = 0.2)'}
local Rplot = {'plot(x, y, col = "grey")', 'curve(f, add = TRUE, n = 1000, lty = 2)',
               'lines(x, yhat, col = 2, lwd = 2)', '$0'}
R.anbs = cat(Rsim, {'fit <- lm(y ~ splines::bs(x, df = ${1:30}))', 'yhat <- fitted(fit)'}, Rplot)
R.anps = cat(Rsim, {'fit <- mgcv::gam(y ~ s(x, bs = "ps", k = ${1:100}))', 'yhat <- fitted(fit)'}, Rplot)
R.anbsdm = cat({'library(datamunger)'}, Rsim,
               {'fit <- BSplineRegression$new(x, y, ${1:30})', 'yhat <- fit$predict(x)'}, Rplot)
R.anpsdm = cat({'library(datamunger)'}, Rsim,
               {'fit <- PSplineRegression$new(x, y, ${1:100})  # lambda by GCV', 'yhat <- fit$predict(x)'}, Rplot)
local Psim = {'rng = np.random.default_rng(1)', 'f = lambda x: np.sin(20 / (x + 0.25))',
              'x = np.sort(rng.uniform(0, 1, 500))', 'y = f(x) + rng.normal(0, 0.2, 500)',
              'grid = np.linspace(0, 1, 1000)'}
local Pplot = {'plt.scatter(x, y, s=5, c="grey")', 'plt.plot(grid, f(grid), "k--")',
               'plt.plot(grid, yhat, "r", lw=2)', 'plt.show()', '$0'}
local Pimp = {'import matplotlib.pyplot as plt, numpy as np'}
P.anbs = cat(Pimp, {'from sklearn.linear_model import LinearRegression', 'from sklearn.pipeline import make_pipeline',
                    'from sklearn.preprocessing import SplineTransformer'}, Psim,
             {'fit = make_pipeline(SplineTransformer(n_knots=${1:28}), LinearRegression()).fit(x[:, None], y)',
              'yhat = fit.predict(grid[:, None])'}, Pplot)
-- The P-spline itself (Eilers and Marx): a B-spline basis, a second-order
-- difference penalty on its coefficients, one linear solve.
P.anps = cat(Pimp, {'from scipy.interpolate import BSpline'}, Psim,
             {'k, n, lam = 3, ${1:100}, ${2:0.003}', 't = np.r_[[0] * k, np.linspace(0, 1, n - k + 1), [1] * k]',
              'B = BSpline.design_matrix(x, t, k).toarray()', 'D = np.diff(np.eye(n), 2, axis=0)',
              'coef = np.linalg.solve(B.T @ B + lam * D.T @ D, B.T @ y)', 'yhat = BSpline(t, coef, k)(grid)'}, Pplot)
P.anbsdm = cat(Pimp, {'from pydatamunge import datamunge as dm'}, Psim,
               {'fit = dm.BSplineRegression(x.tolist(), y.tolist(), ${1:30})', 'yhat = list(fit.predict(grid.tolist()))'},
               Pplot)
P.anpsdm = cat(Pimp, {'from pydatamunge import datamunge as dm'}, Psim,
               {'fit = dm.PSplineRegression(x.tolist(), y.tolist(), ${1:100})  # lambda by GCV',
                'yhat = list(fit.predict(grid.tolist()))'}, Pplot)

-- Group comparisons and tests
R.anaov = {'fit <- aov(Sepal.Length ~ Species, data = iris)', 'summary(fit)', 'TukeyHSD(fit)',
           'boxplot(Sepal.Length ~ Species, data = iris)', '$0'}
P.anaov = {'import matplotlib.pyplot as plt', 'from scipy import stats', 'from sklearn.datasets import load_iris',
           'X, y = load_iris(return_X_y=True)', 'groups = [X[y == k, 0] for k in range(3)]',
           'print(stats.f_oneway(*groups))', 'print(stats.tukey_hsd(*groups))', 'plt.boxplot(groups)', 'plt.show()', '$0'}
R.antt = {'t.test(mpg ~ am, data = mtcars)', 'boxplot(mpg ~ am, data = mtcars)', '$0'}
P.antt = {'import matplotlib.pyplot as plt', 'from scipy import stats', 'from sklearn.datasets import load_iris',
          'X, y = load_iris(return_X_y=True)', 'a, b = X[y == 0, 0], X[y == 1, 0]',
          'print(stats.ttest_ind(a, b, equal_var=False))', 'plt.boxplot([a, b])', 'plt.show()', '$0'}
R.anwil = {'wilcox.test(Ozone ~ Month, data = airquality, subset = Month %in% c(5, 8), exact = FALSE)',
           'boxplot(Ozone ~ Month, data = airquality)', '$0'}
P.anwil = {'import matplotlib.pyplot as plt', 'from scipy import stats', 'from sklearn.datasets import load_iris',
           'X, y = load_iris(return_X_y=True)', 'a, b = X[y == 1, 1], X[y == 2, 1]',
           'print(stats.mannwhitneyu(a, b))', 'plt.boxplot([a, b])', 'plt.show()', '$0'}
R.anchi = {'tab <- margin.table(HairEyeColor, c(1, 2))', 'chisq.test(tab)', 'mosaicplot(tab, shade = TRUE)', '$0'}
P.anchi = {'import matplotlib.pyplot as plt, numpy as np', 'from scipy import stats',
           '# hair (black, brown, red, blond) by eye colour (brown, blue, hazel, green)',
           'tab = np.array([[68, 20, 15, 5], [119, 84, 54, 29], [26, 17, 14, 14], [7, 94, 10, 16]])',
           'print(stats.chi2_contingency(tab))', 'plt.imshow(tab)', 'plt.colorbar()', 'plt.show()', '$0'}
R.ancor = {'cor.test(~ Sepal.Length + Petal.Length, data = iris)', 'pairs(iris[1:4], col = iris$Species)', '$0'}
P.ancor = {'import matplotlib.pyplot as plt, numpy as np', 'from scipy import stats',
           'from sklearn.datasets import load_iris', 'X, y = load_iris(return_X_y=True)',
           'print(stats.pearsonr(X[:, 0], X[:, 2]))', 'plt.imshow(np.corrcoef(X.T), vmin=-1, vmax=1, cmap="RdBu")',
           'plt.colorbar()', 'plt.show()', '$0'}
R.anks = {'x <- split(iris$Sepal.Length, iris$Species)', 'ks.test(x$setosa, x$versicolor)',
          'plot(ecdf(x$setosa), xlim = range(iris$Sepal.Length), main = "")', 'lines(ecdf(x$versicolor), col = 2)', '$0'}
P.anks = {'import matplotlib.pyplot as plt', 'from scipy import stats', 'from sklearn.datasets import load_iris',
          'X, y = load_iris(return_X_y=True)', 'a, b = X[y == 0, 0], X[y == 1, 0]', 'print(stats.ks_2samp(a, b))',
          'stats.ecdf(a).cdf.plot(plt.gca())', 'stats.ecdf(b).cdf.plot(plt.gca())', 'plt.show()', '$0'}
R.annorm = {'x <- iris$Sepal.Width', 'shapiro.test(x)', 'qqnorm(x)', 'qqline(x)', '$0'}
P.annorm = {'import matplotlib.pyplot as plt', 'from scipy import stats', 'from sklearn.datasets import load_iris',
            'x = load_iris().data[:, 1]', 'print(stats.shapiro(x))', 'stats.probplot(x, plot=plt)', 'plt.show()', '$0'}
R.anboot = {'b <- replicate(2000, median(sample(iris$Sepal.Length, replace = TRUE)))',
            'quantile(b, c(0.025, 0.975))', 'hist(b)', '$0'}
P.anboot = {'import matplotlib.pyplot as plt, numpy as np', 'from scipy import stats',
            'from sklearn.datasets import load_iris', 'x = load_iris().data[:, 0]',
            'res = stats.bootstrap((x,), np.median, n_resamples=2000)', 'print(res.confidence_interval)',
            'plt.hist(res.bootstrap_distribution)', 'plt.show()', '$0'}

-- Density
R.ankde = {'d <- density(iris$Petal.Length, bw = "SJ")', 'plot(d)', 'rug(iris$Petal.Length)', '$0'}
P.ankde = {'import matplotlib.pyplot as plt, numpy as np', 'from scipy import stats',
           'from sklearn.datasets import load_iris', 'x = load_iris().data[:, 2]', 'kde = stats.gaussian_kde(x)',
           'xs = np.linspace(x.min() - 1, x.max() + 1, 200)', 'plt.plot(xs, kde(xs))', 'plt.plot(x, 0 * x, "|k")',
           'plt.show()', '$0'}

-- Clustering and dimension reduction
R.ankm = {'km <- kmeans(iris[1:4], centers = ${1:3}, nstart = 10)', 'table(km$cluster, iris$Species)',
          'plot(iris[3:4], col = km$cluster)', 'points(km$centers[, 3:4], pch = 8, cex = 2)', '$0'}
P.ankm = {'import matplotlib.pyplot as plt', 'from sklearn.cluster import KMeans',
          'from sklearn.datasets import load_iris', 'X = load_iris().data',
          'km = KMeans(n_clusters=${1:3}, n_init=10, random_state=0).fit(X)',
          'plt.scatter(X[:, 2], X[:, 3], c=km.labels_)',
          'plt.scatter(km.cluster_centers_[:, 2], km.cluster_centers_[:, 3], marker="*", s=200, c="k")',
          'plt.show()', '$0'}
R.anelbow = {'wss <- sapply(1:8, \\(k) kmeans(iris[1:4], k, nstart = 10)$tot.withinss)',
             'plot(1:8, wss, type = "b", xlab = "k", ylab = "within-cluster sum of squares")', '$0'}
P.anelbow = {'import matplotlib.pyplot as plt', 'from sklearn.cluster import KMeans',
             'from sklearn.datasets import load_iris', 'X = load_iris().data',
             'wss = [KMeans(k, n_init=10, random_state=0).fit(X).inertia_ for k in range(1, 9)]',
             'plt.plot(range(1, 9), wss, "o-")', 'plt.xlabel("k")', 'plt.show()', '$0'}
R.anhc = {'hc <- hclust(dist(scale(USArrests)), method = "ward.D2")', 'plot(hc)', 'rect.hclust(hc, k = ${1:4})',
          'cutree(hc, k = $1)', '$0'}
P.anhc = {'import matplotlib.pyplot as plt', 'from scipy.cluster import hierarchy',
          'from sklearn.datasets import load_iris', 'X = load_iris().data', 'Z = hierarchy.linkage(X, "ward")',
          'print(hierarchy.fcluster(Z, ${1:3}, "maxclust"))', 'hierarchy.dendrogram(Z, no_labels=True)',
          'plt.show()', '$0'}
R.anpca = {'pca <- prcomp(iris[1:4], scale. = TRUE)', 'summary(pca)', 'plot(pca$x[, 1:2], col = iris$Species)', '$0'}
P.anpca = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_iris',
           'from sklearn.decomposition import PCA', 'from sklearn.preprocessing import scale',
           'X, y = load_iris(return_X_y=True)', 'pca = PCA(2).fit(scale(X))', 'print(pca.explained_variance_ratio_)',
           'Z = pca.transform(scale(X))', 'plt.scatter(Z[:, 0], Z[:, 1], c=y)', 'plt.show()', '$0'}
R.anmds = {'mds <- cmdscale(eurodist)', 'plot(mds, type = "n", asp = 1)', 'text(mds, labels = labels(eurodist))', '$0'}
P.anmds = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_iris',
           'from sklearn.manifold import MDS', 'X, y = load_iris(return_X_y=True)',
           'Z = MDS(2, n_init=1, init="classical_mds").fit_transform(X)', 'plt.scatter(Z[:, 0], Z[:, 1], c=y)', 'plt.show()', '$0'}

-- Classification
R.anlda = {'fit <- MASS::lda(Species ~ ., data = iris)', 'fit', 'plot(predict(fit)$x, col = iris$Species)', '$0'}
P.anlda = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_iris',
           'from sklearn.discriminant_analysis import LinearDiscriminantAnalysis',
           'X, y = load_iris(return_X_y=True)', 'lda = LinearDiscriminantAnalysis().fit(X, y)',
           'print(lda.score(X, y))', 'Z = lda.transform(X)', 'plt.scatter(Z[:, 0], Z[:, 1], c=y)', 'plt.show()', '$0'}
R.antree = {'fit <- rpart::rpart(Species ~ ., data = iris)', 'fit', 'plot(fit, margin = 0.1)', 'text(fit)', '$0'}
P.antree = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_iris',
            'from sklearn.tree import DecisionTreeClassifier, plot_tree', 'iris = load_iris()',
            'tree = DecisionTreeClassifier(max_depth=${1:3}).fit(iris.data, iris.target)',
            'plot_tree(tree, feature_names=iris.feature_names, class_names=iris.target_names, filled=True)',
            'plt.show()', '$0'}
R.anknn = {'test <- sample(nrow(iris), 50)',
           'pred <- class::knn(iris[-test, 1:4], iris[test, 1:4], iris$Species[-test], k = ${1:5})',
           'table(pred, iris$Species[test])', 'plot(iris[test, 3:4], col = pred)', '$0'}
P.anknn = {'import matplotlib.pyplot as plt', 'from sklearn.datasets import load_iris',
           'from sklearn.model_selection import train_test_split', 'from sklearn.neighbors import KNeighborsClassifier',
           'X, y = load_iris(return_X_y=True)', 'Xtr, Xte, ytr, yte = train_test_split(X, y, random_state=0)',
           'knn = KNeighborsClassifier(${1:5}).fit(Xtr, ytr)', 'print(knn.score(Xte, yte))',
           'plt.scatter(Xte[:, 2], Xte[:, 3], c=knn.predict(Xte))', 'plt.show()', '$0'}

-- Time series and survival
R.ants = {'plot(decompose(AirPassengers, type = "multiplicative"))', '$0'}
P.ants = {'import matplotlib.pyplot as plt, statsmodels.api as sm',
          'co2 = sm.datasets.co2.load_pandas().data.co2.resample("MS").mean().ffill()',
          'sm.tsa.seasonal_decompose(co2).plot()', 'plt.show()', '$0'}
R.anarima = {'fit <- arima(log(AirPassengers), order = c(0, 1, 1), seasonal = c(0, 1, 1))',
             'fc <- predict(fit, n.ahead = ${1:24})', 'ts.plot(AirPassengers, exp(fc$pred), lty = 1:2)', '$0'}
P.anarima = {'import matplotlib.pyplot as plt, statsmodels.api as sm',
             'co2 = sm.datasets.co2.load_pandas().data.co2.resample("MS").mean().ffill()',
             'fit = sm.tsa.SARIMAX(co2, order=(0, 1, 1), seasonal_order=(0, 1, 1, 12)).fit(disp=False)',
             'co2.plot()', 'fit.forecast(${1:24}).plot()', 'plt.show()', '$0'}
R.ansurv = {'library(survival)', 'fit <- survfit(Surv(time, status) ~ sex, data = lung)', 'fit',
            'plot(fit, col = 1:2)', '$0'}
P.ansurv = {'import matplotlib.pyplot as plt, numpy as np, statsmodels.api as sm',
            '# simulated: exponential lifetimes, about 30% censored',
            'rng = np.random.default_rng(0)', 'time, died = rng.exponential(10, 100), rng.random(100) < 0.7',
            'sm.SurvfuncRight(time, died).plot()', 'plt.show()', '$0'}

-- C++: the same an* triggers as whole programs on datamunge (the C++ library
-- the *dm snippets bind), built in a dmcppflake shell by each one's first
-- line. datamunge bundles iris, mtcars, airquality, faithful and
-- air_passengers, so analyses on R datasets it lacks use iris instead, as
-- Python does. Where datamunge has no routine (a KDE, a seasonal
-- decomposition, Kaplan-Meier) the snippet computes it in a few lines, as
-- Python's anps does. No display is assumed: each plot is saved as plot.png.
local C = mep.snippets.cpp
local function cpp(includes, body)
  local out = {'// c++ -std=c++23 main.cpp $(pkg-config --cflags --libs datamunge)', '#include <dm/dm.hpp>'}
  for _, h in ipairs(includes) do out[#out + 1] = '#include <' .. h .. '>' end
  out[#out + 1] = ''
  out[#out + 1] = 'int main() {'
  for _, l in ipairs(body) do out[#out + 1] = l == '' and '' or '    ' .. l end
  for _, l in ipairs({'    $0', '    return 0;', '}'}) do out[#out + 1] = l end
  return out
end
local IRIS = {'const auto iris = dm::datasets::iris();',
              'const std::vector<std::string> features{"Sepal.Length", "Sepal.Width", "Petal.Length", "Petal.Width"};'}
local SPECIES = {'const auto species = iris.string_column("Species").values();'}
-- Sepal.Length (or another column) split by species, in species order.
local function bysp(col)
  return {'std::map<std::string, std::vector<double>> by;',
          'for (std::size_t i = 0; i < iris.nrows(); ++i)',
          '    by[iris.string_at("Species", i)].push_back(iris.double_at("' .. col .. '", i));'}
end
-- One colour per cluster or class label (0, 1, 2, ...).
local COLOURS = {'const std::vector<dm::RGBA> palette{"blue", "red", "green", "magenta", "cyan", "yellow", "black", "grey"};',
                 'std::vector<dm::RGBA> colours;'}

-- Regression
C.anlm = cpp({}, cat(IRIS, {
  'const dm::stats::LM fit(iris, "Petal.Width ~ Petal.Length");', 'fit.print_summary();',
  'const auto& b = fit.coefficients();',
  'dm::Plot().points(iris.numeric_column("Petal.Length").values(), iris.numeric_column("Petal.Width").values())',
  '    .abline(b[0], b[1]).title("Linear regression").xlab("Petal.Length").ylab("Petal.Width").save("plot.png");'}))
C.anlogit = cpp({}, {
  'const auto mtcars = dm::datasets::mtcars();',
  'const dm::stats::GLM fit(mtcars, "am ~ wt", {.family = dm::stats::GLMFamily::Binomial});', 'fit.print_summary();',
  'const auto wt = dm::seql(1.5, 5.5, 200);', 'dm::dstruct::DataFrame grid;', 'grid.add_column("wt", wt);',
  'dm::Plot().points(mtcars.numeric_column("wt").values(), mtcars.numeric_column("am").values())',
  '    .lines(wt, fit.predict(grid), "", "black")',
  '    .title("Logistic regression").xlab("wt").ylab("am (manual)").save("plot.png");'})
C.anloess = cpp({}, {
  'const auto faithful = dm::datasets::faithful();',
  'const auto x = faithful.numeric_column("waiting").values(), y = faithful.numeric_column("eruptions").values();',
  'const auto fit = dm::stats::lowess(x, y);',
  'dm::Plot().points(x, y).lines(fit.x, fit.y, "", "black")',
  '    .title("Lowess smoother").xlab("waiting").ylab("eruptions").save("plot.png");'})

-- Splines, on the simulated curve of the R and Python set. anbs is R's
-- lm(y ~ bs(x)): a B-spline basis as the design of an ordinary LM. The
-- *dm pair fit with datamunge's BSplineRegression / PSplineRegression.
local Csim = {'dm::set_seed(1);', 'auto f = [](const dm::Vector<>& x) { return dm::sin(20 / (x + 0.25)); };',
              'const auto x = dm::runif(0, 1, 500);', 'const auto y = f(x) + dm::rnorm(0, 0.2, 500);',
              'const auto grid = dm::seql(0, 1, 1000);'}
local function Cplot(title)
  return {'dm::Plot()', '    .title("' .. title .. '")', '    .points(x, y, "", "grey", 2.5)',
          '    .lines(grid, f(grid), "", "black", 1)', '    .lines(grid, yhat, "", "red", 2)', '    .save("plot.png");'}
end
C.anbs = cpp({}, cat(Csim, {
  'const dm::Bspline basis(0, 1, dm::seql(0, 1, ${1:28}));  // cubic, on equally spaced knots',
  'const dm::stats::LM fit(y, basis.eval(x));', 'const auto& b = fit.coefficients();  // intercept first',
  'const auto B = basis.eval(grid);', 'std::vector<double> yhat(grid.size(), b[0]);',
  'for (std::size_t i = 0; i < B.rows(); ++i)', '    for (std::size_t j = 0; j < B.cols(); ++j) yhat[i] += B(i, j) * b[j + 1];'},
  Cplot('B-spline regression')))
-- The P-spline with lambda as a field, as Python's anps; anpsdm picks it by GCV.
C.anps = cpp({}, cat(Csim, {
  'const dm::PSplineRegression fit(x, y, ${1:100}, ${2:0.003});  // basis size, lambda',
  'const auto yhat = fit.predict(grid);'}, Cplot('P-spline regression')))
C.anbsdm = cpp({}, cat(Csim, {'const dm::BSplineRegression fit(x, y, ${1:30});', 'const auto yhat = fit.predict(grid);'},
                   Cplot('B-spline regression')))
C.anpsdm = cpp({}, cat(Csim, {'const dm::PSplineRegression fit(x, y, ${1:100});  // lambda by GCV',
                              'const auto yhat = fit.predict(grid);'}, Cplot('P-spline regression')))

-- Group comparisons and tests. Test results print with std::print.
C.anaov = cpp({'print'}, {
  'const auto iris = dm::datasets::iris();',
  'const dm::stats::LM fit(iris, "Sepal.Length ~ Species");', 'std::print("{}\\n", fit.anova_frame());',
  '// Tukey HSD, as R and Python: family-wise intervals and adjusted p for every pair.',
  'const dm::stats::TukeyHSD hsd(iris, "Sepal.Length ~ Species");',
  'std::print("{}\\n", hsd.frame().to_md({.scientific = {"p_adj"}}));',
  'dm::graphics::RLayout::create(1, 2)', '    .size(1600, 560)',
  '    .add(dm::Plot::boxplot(iris, "Sepal.Length", "Species").title("Sepal.Length by species"))',
  '    .add(hsd.plot())', '    .save("plot.png");'})
C.antt = cpp({'print'}, {
  'const auto mtcars = dm::datasets::mtcars();', 'std::vector<double> automatic, manual;',
  'for (std::size_t i = 0; i < mtcars.nrows(); ++i)',
  '    (mtcars.double_at("am", i) == 1 ? manual : automatic).push_back(mtcars.double_at("mpg", i));',
  'std::print("{}\\n", dm::stats::t_test_two_sample(automatic, manual));',
  'dm::Plot::boxplot({automatic, manual}, {"automatic", "manual"}).title("mpg by transmission").save("plot.png");'})
C.anwil = cpp({'print'}, {
  'const auto airquality = dm::datasets::airquality();', 'std::vector<double> may, august;',
  'for (std::size_t i = 0; i < airquality.nrows(); ++i) {',
  '    const auto ozone = airquality.optional_double_at("Ozone", i);',
  '    const double month = airquality.double_at("Month", i);', '    if (ozone && month == 5) may.push_back(*ozone);',
  '    if (ozone && month == 8) august.push_back(*ozone);', '}',
  'std::print("{}\\n", dm::stats::wilcoxon_rank_sum_test(may, august));',
  'dm::Plot::boxplot({may, august}, {"May", "August"}).title("Ozone by month").save("plot.png");'})
C.anchi = cpp({'print'}, {
  '// Hair (black, brown, red, blond) by eye colour (brown, blue, hazel, green), from R\'s HairEyeColor.',
  'const std::vector<std::vector<double>> tab{{68, 20, 15, 5}, {119, 84, 54, 29}, {26, 17, 14, 14}, {7, 94, 10, 16}};',
  'std::vector<double> cells;', 'for (const auto& row : tab) cells.insert(cells.end(), row.begin(), row.end());',
  'std::print("{}\\n", dm::stats::chi_squared_test_independence(cells, 4, 4));',
  'dm::Plot().image({0, 1, 2, 3}, {0, 1, 2, 3}, tab)',
  '    .x_ticks({0, 1, 2, 3}, {"black", "brown", "red", "blond"})',
  '    .y_ticks({0, 1, 2, 3}, {"brown", "blue", "hazel", "green"})',
  '    .title("Hair by eye colour").xlab("hair").ylab("eye").save("plot.png");'})
C.ancor = cpp({'print'}, cat(IRIS, {
  'std::print("{}\\n", dm::stats::pearson_correlation_test(iris.numeric_column("Sepal.Length").values(),',
  '                                                       iris.numeric_column("Petal.Length").values()));',
  'dm::Plot().points(iris.numeric_column("Sepal.Length").values(), iris.numeric_column("Petal.Length").values())',
  '    .title("Correlation").xlab("Sepal.Length").ylab("Petal.Length").save("plot.png");'}))
C.anks = cpp({'algorithm', 'map', 'print'}, cat(IRIS, bysp('Sepal.Length'), {
  'std::print("{}\\n", dm::stats::ks_test_two_sample(by["setosa"], by["versicolor"]));',
  '// An empirical CDF as a step line.', 'auto ecdf = [](std::vector<double> v) {',
  '    std::ranges::sort(v);', '    std::vector<double> x, y;', '    for (std::size_t i = 0; i < v.size(); ++i) {',
  '        x.insert(x.end(), {v[i], v[i]});',
  '        y.insert(y.end(), {double(i) / v.size(), double(i + 1) / v.size()});', '    }',
  '    return std::pair{x, y};', '};', 'const auto [x1, y1] = ecdf(by["setosa"]);',
  'const auto [x2, y2] = ecdf(by["versicolor"]);',
  'dm::Plot().lines(x1, y1, "setosa", "black").lines(x2, y2, "versicolor", "red")',
  '    .title("Empirical CDFs").xlab("Sepal.Length").ylab("Fn(x)").save("plot.png");'}))
C.annorm = cpp({'print'}, cat(IRIS, {
  'const auto x = iris.numeric_column("Sepal.Width").values();',
  'std::print("{}\\n", dm::stats::shapiro_francia_test(x));  // Shapiro-Wilk\'s close cousin',
  'dm::Plot::qqnorm(x).qqline(x).save("plot.png");'}))
C.anboot = cpp({'print'}, cat(IRIS, {
  'const auto x = iris.numeric_column("Sepal.Length").values();',
  'const auto b = dm::stats::Bootstrap().run(x, [](const std::vector<double>& s) { return dm::median(s); });',
  'std::print("median {}, 95% interval [{}, {}]\\n", b.estimate, b.percentile_interval.first,',
  '           b.percentile_interval.second);', 'dm::Histogram(b.replicates, 20).set_title("Bootstrap medians").save("plot.png");'}))

-- Density: a Gaussian kernel with Scott's bandwidth, as scipy's gaussian_kde.
C.ankde = cpp({'algorithm', 'cmath', 'numbers'}, cat(IRIS, {
  'const auto x = iris.numeric_column("Petal.Length").values();',
  'const double h = dm::sd(x) * std::pow(double(x.size()), -0.2);',
  'const auto xs = dm::seql(std::ranges::min(x) - 1, std::ranges::max(x) + 1, 200);',
  'std::vector<double> density;', 'for (const double t : xs) {', '    double sum = 0;',
  '    for (const double xi : x) sum += std::exp(-0.5 * (t - xi) * (t - xi) / (h * h));',
  '    density.push_back(sum / (x.size() * h * std::sqrt(2 * std::numbers::pi)));', '}',
  'dm::Plot().lines(xs, density, "", "black").points(x, std::vector<double>(x.size(), 0.0), "", "grey", 2)',
  '    .title("Kernel density").xlab("Petal.Length").ylab("density").save("plot.png");'}))

-- Clustering and dimension reduction
C.ankm = cpp({}, cat(IRIS, {
  'const dm::stats::KMeans km(iris, features, {.n_clusters = ${1:3}});', 'km.print_summary();'}, COLOURS, {
  'for (const auto label : km.labels()) colours.push_back(palette[label % palette.size()]);',
  'const auto& centers = km.cluster_centers();', 'std::vector<double> cx, cy;',
  'for (std::size_t c = 0; c < centers.rows(); ++c) {', '    cx.push_back(centers(c, 2));',
  '    cy.push_back(centers(c, 3));', '}',
  'dm::Plot().points_colored(iris.numeric_column("Petal.Length").values(), iris.numeric_column("Petal.Width").values(),',
  '                          colours)', '    .points(cx, cy, "", "black", 10)',
  '    .title("k-means clusters").xlab("Petal.Length").ylab("Petal.Width").save("plot.png");'}))
C.anelbow = cpp({}, cat(IRIS, {
  'std::vector<double> k, wss;', 'for (std::size_t n = 1; n <= 8; ++n) {', '    k.push_back(n);',
  '    wss.push_back(dm::stats::KMeans(iris, features, {.n_clusters = n}).inertia());', '}',
  'dm::Plot().lines(k, wss).points(k, wss)',
  '    .title("Elbow plot").xlab("k").ylab("within-cluster sum of squares").save("plot.png");'}))
C.anhc = cpp({}, cat(IRIS, {
  'const dm::stats::AgglomerativeClustering hc(iris, features, {.n_clusters = ${1:3}});  // Ward linkage',
  'hc.print_summary();', 'dm::stats::plot_dendrogram(hc).save("plot.png");'}))
C.anpca = cpp({}, cat(IRIS, SPECIES, {
  'const dm::stats::PCA pca(iris, features, {true, true});  // centred and scaled', 'pca.print_summary();',
  'pca.plot_scores(species).save("plot.png");'}))
C.anmds = cpp({}, cat(IRIS, SPECIES, {
  'const dm::stats::MDS mds(iris, features);  // classical', 'mds.print_summary();',
  'mds.plot_embedding(species).save("plot.png");'}))

-- Classification
C.anlda = cpp({}, cat(IRIS, {
  'const dm::stats::LDA fit(iris, "Species ~ Sepal.Length + Sepal.Width + Petal.Length + Petal.Width");',
  'fit.print_summary();', 'fit.plot_discriminants().save("plot.png");'}))
C.antree = cpp({}, cat(IRIS, {
  'const dm::stats::DecisionTreeClassifier tree(',
  '    iris, "Species ~ Sepal.Length + Sepal.Width + Petal.Length + Petal.Width", {.max_depth = ${1:3}});',
  'tree.print_summary();', 'tree.plot_tree().save_svg("plot.svg");'}))
C.anknn = cpp({'print'}, cat(IRIS, {
  'const auto [train, test] = dm::stats::train_test_split(iris, 1.0 / 3, 1, "Species");',
  'const dm::stats::KNNClassifier knn(train, "Species ~ Sepal.Length + Sepal.Width + Petal.Length + Petal.Width",',
  '                                   {.k = ${1:5}});',
  'const auto pred = knn.predict(test);', 'std::size_t right = 0;',
  'for (std::size_t i = 0; i < pred.size(); ++i) right += pred[i] == test.string_at("Species", i);',
  'std::print("test accuracy {}/{}\\n", right, pred.size());',
  'knn.plot_classification(test, "Petal.Length", "Petal.Width").save("plot.png");'}))

-- Time series and survival, on AirPassengers as in R.
local AP = {'const auto passengers = dm::datasets::air_passengers().numeric_column("passengers").values();',
            'std::vector<double> t;', 'for (std::size_t i = 0; i < passengers.size(); ++i) t.push_back(1949 + i / 12.0);'}
-- Classical multiplicative decomposition, as R's decompose(): a centred
-- 2x12 moving average for the trend, monthly means of y / trend for the
-- seasonal factors (scaled to average 1), and what is left.
C.ants = cpp({}, cat(AP, {
  'const std::size_t n = passengers.size();', 'std::vector<double> tt, trend, seasonal(n), random, month(12), count(12);',
  'for (std::size_t i = 6; i + 6 < n; ++i) {', '    double sum = (passengers[i - 6] + passengers[i + 6]) / 2;',
  '    for (std::size_t j = i - 5; j <= i + 5; ++j) sum += passengers[j];', '    tt.push_back(t[i]);',
  '    trend.push_back(sum / 12);', '    month[i % 12] += passengers[i] / trend.back();', '    ++count[i % 12];', '}',
  'double mean = 0;', 'for (std::size_t m = 0; m < 12; ++m) mean += month[m] / count[m] / 12;',
  'for (std::size_t i = 0; i < n; ++i) seasonal[i] = month[i % 12] / count[i % 12] / mean;',
  'for (std::size_t k = 0; k < tt.size(); ++k) random.push_back(passengers[k + 6] / (trend[k] * seasonal[k + 6]));',
  'dm::graphics::RLayout::create(2, 2)', '    .add(dm::Plot().lines(t, passengers).title("observed"))',
  '    .add(dm::Plot().lines(tt, trend).title("trend"))', '    .add(dm::Plot().lines(t, seasonal).title("seasonal"))',
  '    .add(dm::Plot().points(tt, random).title("random"))', '    .size(1200, 800)', '    .save("plot.png");'}))
C.anarima = cpp({'cmath'}, cat(AP, {
  '// The airline model, ARIMA(0,1,1)(0,1,1)[12], on the log scale.', 'std::vector<double> logged;',
  'for (const double p : passengers) logged.push_back(std::log(p));',
  'const dm::stats::ARIMA fit(logged, {.d = 1, .q = 1, .seasonal_d = 1, .seasonal_q = 1, .seasonal_period = 12,',
  '                                    .include_mean = false});',
  'const auto fc = fit.forecast(${1:24});', 'std::vector<double> tf, yf;',
  'for (std::size_t h = 0; h < fc.size(); ++h) {', '    tf.push_back(t.back() + (h + 1) / 12.0);',
  '    yf.push_back(std::exp(fc[h]));', '}', 'dm::Plot().lines(t, passengers, "", "black").lines(tf, yf, "forecast", "red")',
  '    .title("AirPassengers").xlab("year").ylab("passengers").save("plot.png");'}))
-- Kaplan-Meier by hand, on simulated lifetimes as in Python.
C.ansurv = cpp({'algorithm', 'cmath', 'numeric'}, {
  '// Simulated: exponential lifetimes (mean 10), about 30% censored.', 'dm::set_seed(1);',
  'const auto u = dm::runif(0, 1, 100), died = dm::runif(0, 1, 100);', 'std::vector<double> time;',
  'for (const double v : u) time.push_back(-10 * std::log(v));',
  'std::vector<std::size_t> order(time.size());', 'std::iota(order.begin(), order.end(), 0);',
  'std::ranges::sort(order, {}, [&](std::size_t i) { return time[i]; });',
  'std::vector<double> x{0}, s{1};', 'double surv = 1;', 'for (std::size_t k = 0; k < order.size(); ++k) {',
  '    if (died[order[k]] >= 0.7) continue;  // censored', '    const double at = time[order[k]];',
  '    x.insert(x.end(), {at, at});', '    s.push_back(surv);', '    surv *= 1 - 1.0 / (order.size() - k);',
  '    s.push_back(surv);', '}',
  'dm::Plot().lines(x, s).title("Kaplan-Meier").xlab("time").ylab("survival").ylim(0, 1).save("plot.png");'})
