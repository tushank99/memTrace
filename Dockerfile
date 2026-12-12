FROM python:3.11-slim

WORKDIR /app

RUN if [ -f /etc/apt/sources.list.d/debian.sources ]; then sed -i 's|http://|https://|g' /etc/apt/sources.list.d/debian.sources; fi \
    && if [ -f /etc/apt/sources.list ]; then sed -i 's|http://|https://|g' /etc/apt/sources.list; fi \
    && apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    git \
    curl \
    time \
    && rm -rf /var/lib/apt/lists/*

COPY python/requirements.txt /app/python/requirements.txt
RUN pip install --no-cache-dir -r /app/python/requirements.txt

COPY CMakeLists.txt /app/CMakeLists.txt
COPY cpp /app/cpp
COPY python /app/python
COPY scripts /app/scripts

RUN cmake -B /app/build -DCMAKE_BUILD_TYPE=Release -DMEMTRACE_BUILD_TESTS=OFF \
    && cmake --build /app/build -j

ENV PYTHONPATH=/app/python
ENV PATH="/app/build:${PATH}"

EXPOSE 8000

CMD ["uvicorn", "memtrace.api.app:app", "--host", "0.0.0.0", "--port", "8000"]
