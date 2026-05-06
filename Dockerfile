# Tiny nginx image to serve the single-file app
FROM nginx:1.27-alpine

# Drop the default site
RUN rm -f /etc/nginx/conf.d/default.conf

# Custom config: gzip, sane caching, healthcheck endpoint
COPY nginx.conf /etc/nginx/conf.d/app.conf

# The app
COPY index.html /usr/share/nginx/html/index.html

# Coolify health probe target
RUN echo 'ok' > /usr/share/nginx/html/healthz

EXPOSE 80

HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
  CMD wget -q -O - http://127.0.0.1/healthz || exit 1
